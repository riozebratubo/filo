// Filo's phone and camera engine (src/mtp.h) run from a command line against a
// device that is plugged in, with nothing of the app around it: so what it
// answers can be compared before and after a change to it
// (tools/mtp-test/run.ps1).
//
//   mtp_test "<verb>|<arg>|<arg>..." ...
//
// A path is typed as the app shows one, with "@" for the device's name
// ("@\DCIM\Camera"); the first device that is ready is the one spoken to.
// What is on the phone is the user's own: a listing is printed as its counts
// and one hash of its sorted lines, never its names -- but with "names" as a
// last argument (the harness's own scratch folder).
//
// Reading:
//   devices | describe | paths|P | list|P[|fresh][|names] | cached|P | stat|P
//   walk|P | thumb-first|P | download-first|P|<local file> | read-first|P
// Changing what is on the device (run.ps1 -Write only, inside its own folder):
//   mkdir|P|name | mkfile|P|name | rename|P|name | remove|P
//   upload|<local file>|P|name | download|P|<local file>
//   copy|P|<folder P>|name | move|P|<folder P>|name | same|A|B
//   upload-stop|<local file>|P|name|<bytes after which it is given up>
// Other:
//   wait|<ms>

#include "src/listing.h"
#include "src/mtp.h"
#include "src/os.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using namespace fx;

namespace {

uint64_t fnv(const void* p, size_t n, uint64_t h = 1469598103934665603ull)
{
    const uint8_t* b = (const uint8_t*)p;
    for (size_t i = 0; i < n; ++i) {
        h ^= b[i];
        h *= 1099511628211ull;
    }
    return h;
}

std::vector<std::string> fields(const std::string& s)
{
    std::vector<std::string> out;
    for (size_t at = 0;;) {
        const size_t bar = s.find('|', at);
        out.push_back(s.substr(at, bar == std::string::npos ? std::string::npos : bar - at));
        if (bar == std::string::npos)
            break;
        at = bar + 1;
    }
    return out;
}

mtp::Device g_dev;

// "@\DCIM" as the device's own path ("" when there is no such place).
PathStr dev_path(const std::string& typed)
{
    PathStr t = widen(typed);
    if (!t.empty() && t[0] == FX_T('@'))
        t = g_dev.name + t.substr(1);
    return mtp::parse_display(t);
}

// A device path as it is shown, the device's name "@" again.
std::string shown(const PathStr& path)
{
    PathStr s = mtp::display(path);
    if (s.compare(0, g_dev.name.size(), g_dev.name) == 0)
        s = FX_T("@") + s.substr(g_dev.name.size());
    return narrow(s);
}

// A date as the report writes it: one of the last day (an item the run itself
// made, dated now) is "today", so two runs say the same.
std::string date_of(int64_t ticks)
{
    static const int64_t now = os::now_ticks();
    if (ticks > now - 24LL * 3600 * 10000000LL)
        return "today";
    return std::to_string((long long)ticks);
}

std::vector<std::string> lines_of(const Listing& l)
{
    std::vector<std::string> out;
    for (const Entry& e : l.entries) {
        char buf[96];
        std::snprintf(buf, sizeof buf, "  %s %lld %s %08X", Listing::is_dir(e) ? "dir " : "file", (long long)e.size,
                      date_of(e.mtime).c_str(), (unsigned)e.attrs);
        out.push_back(narrow(l.name(e), e.len) + buf);
    }
    std::sort(out.begin(), out.end());
    return out;
}

void print_listing(const Listing& l, bool names)
{
    const std::vector<std::string> lines = lines_of(l);
    uint64_t h = fnv("", 0);
    for (const std::string& s : lines)
        h = fnv(s.data(), s.size() + 1, h);
    std::printf("  %d folders, %d files, %lld bytes, %zu entries, %zu paths, lines %016llx\n", l.dirs, l.files,
                (long long)l.bytes, l.entries.size(), l.paths.size(), (unsigned long long)h);
    if (names)
        for (const std::string& s : lines)
            std::printf("  %s\n", s.c_str());
}

// The first of a folder's files by name that `want` takes: its name ("" for none).
template <class F> PathStr first_file(const PathStr& dir, Entry& found, F want)
{
    Listing           l;
    std::atomic<bool> cancel{ false };
    if (!mtp::list(dir, l, cancel))
        return PathStr();
    std::vector<std::pair<PathStr, Entry>> files;
    for (const Entry& e : l.entries)
        if (!Listing::is_dir(e) && want(e, PathStr(l.name(e), e.len)))
            files.push_back({ PathStr(l.name(e), e.len), e });
    if (files.empty())
        return PathStr();
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    found = files[0].second;
    return files[0].first;
}

void print_local(const PathStr& file, int64_t want_mtime)
{
    std::string text;
    os::Info    info;
    if (!os::stat(file, info)) {
        std::printf("  local: not there\n");
        return;
    }
    os::File f;
    uint64_t h = fnv("", 0);
    if (f.open_read(file)) {
        std::vector<uint8_t> buf(1 << 20);
        for (uint32_t got = 0; f.read(buf.data(), (uint32_t)buf.size(), got) && got;)
            h = fnv(buf.data(), got, h);
    }
    std::printf("  local: %lld bytes, attrs %08X, bytes %016llx, date %s\n", (long long)info.size, (unsigned)info.attrs,
                (unsigned long long)h, want_mtime == 0 ? "-" : info.mtime == want_mtime ? "kept" : "other");
}

uint64_t g_progress = 0;
mtp::Control control()
{
    g_progress = 0;
    mtp::Control c;
    c.keep_going = [] { return true; };
    c.progress   = [](uint64_t n) { g_progress += n; };
    c.unread     = [](const PathStr& folder) { std::printf("  unread: %s\n", shown(folder).c_str()); };
    return c;
}

void run(const std::vector<std::string>& a)
{
    const std::string& verb  = a[0];
    const bool         names = a.back() == "names";
    auto arg = [&](size_t i) { return i < a.size() ? a[i] : std::string(); };
    std::atomic<bool> cancel{ false };
    PathStr           error, made;

    if (verb == "wait") {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(arg(1).c_str())));
    } else if (verb == "devices") {
        for (const mtp::Device& d : mtp::devices()) {
            std::printf("  kind %d, ready %d, note \"%s\", reads in chunks %d, writes in chunks %d, key %s\n", (int)d.kind,
                        (int)d.ready, narrow(d.note).c_str(), (int)d.partial_read, (int)d.partial_write,
                        d.key.empty() ? "none" : "there");
            for (const mtp::Storage& s : d.storages)
                std::printf("  storage %08X \"%s\" capacity %llu read-only %d\n", (unsigned)s.id, narrow(s.description).c_str(),
                            (unsigned long long)s.capacity, (int)s.read_only);
        }
    } else if (verb == "describe") {
        // (Without its first line -- the device's id -- and the chunk, which follows the speed.)
        std::string s = narrow(mtp::describe(g_dev.key));
        size_t      at = s.find("\r\n");
        s = at == std::string::npos ? s : s.substr(at + 2);
        at = s.find("  chunk:");
        const size_t ops = s.find("\r\nops:");
        if (at != std::string::npos && ops != std::string::npos)
            s.erase(at, ops - at);
        for (char& c : s)
            if (c == '\r')
                c = ' ';
        std::printf("  %s\n", s.c_str());
    } else if (verb == "paths") {
        const PathStr p = dev_path(arg(1));
        mtp::Where    w;
        const bool    ok = mtp::split(p, w);
        std::printf("  is one %d, split %d, storage %d, parts %zu\n", (int)mtp::is_mtp(p), (int)ok, (int)(w.storage != 0),
                    w.parts.size());
        std::printf("  shown \"%s\", leaf \"%s\", up \"%s\"\n", shown(p).c_str(),
                    mtp::leaf(p) == g_dev.name ? "@" : narrow(mtp::leaf(p)).c_str(),
                    mtp::up(p).empty() ? "" : shown(mtp::up(p)).c_str());
        for (const auto& c : mtp::crumbs(p))
            std::printf("  crumb \"%s\" -> \"%s\"\n", c.first == g_dev.name ? "@" : narrow(c.first).c_str(), shown(c.second).c_str());
        std::printf("  opens at \"%s\", again \"%s\"\n", shown(mtp::open_path(g_dev.key)).c_str(),
                    shown(mtp::path_of(w.device, w.storage, w.parts)).c_str());
        mtp::Device d;
        std::printf("  device of it %d, present %d, same storage as itself %d, moves itself %d\n", (int)mtp::device_of(p, d),
                    (int)mtp::present(g_dev.key), (int)mtp::same_storage(p, p), (int)mtp::moves_itself(p, p));
    } else if (verb == "list" || verb == "cached") {
        const PathStr p = dev_path(arg(1));
        Listing       l;
        const bool    ok = verb == "list" ? mtp::list(p, l, cancel, arg(2) == "fresh") : mtp::cached(p, l);
        std::printf("  %s, error %u\n", ok ? "ok" : "failed", (unsigned)l.error);
        if (ok)
            print_listing(l, names);
    } else if (verb == "stat") {
        mtp::Info  i;
        const bool ok = mtp::stat(dev_path(arg(1)), i);
        std::printf("  %s, folder %d, size %llu, date %s, name %016llx\n", ok ? "ok" : "failed", (int)i.dir,
                    (unsigned long long)i.size, date_of(i.mtime).c_str(), (unsigned long long)fnv(i.name.data(), i.name.size() * sizeof(Char)));
    } else if (verb == "walk") {
        const PathStr            p = dev_path(arg(1));
        std::vector<std::string> all;
        size_t                   folders = 0;
        const bool ok = mtp::walk(p, cancel, [&](const PathStr& rel, const Listing& l) {
            ++folders;
            for (const std::string& s : lines_of(l))
                all.push_back(narrow(rel) + "|" + s);
        });
        std::sort(all.begin(), all.end());
        uint64_t h = fnv("", 0);
        for (const std::string& s : all)
            h = fnv(s.data(), s.size() + 1, h);
        uint64_t   bytes = 0;
        const bool kept  = mtp::kept_size(p, bytes);
        std::printf("  %s, %zu folders, %zu entries, lines %016llx\n", ok ? "ok" : "failed", folders, all.size(), (unsigned long long)h);
        std::printf("  walked %d, kept size %d: %llu bytes\n", (int)mtp::walked(p), (int)kept, (unsigned long long)bytes);
        if (names)
            for (const std::string& s : all)
                std::printf("  %s\n", s.c_str());
    } else if (verb == "thumb-first") {
        const PathStr dir = dev_path(arg(1));
        Entry         e{};
        const PathStr name = first_file(dir, e, [](const Entry& x, const PathStr& n) {
            return x.size > 0 && n.size() > 4 && os::same_text(n.substr(n.size() - 4), FX_T(".jpg"));
        });
        if (name.empty()) {
            std::printf("  no picture there\n");
            return;
        }
        const std::vector<uint8_t> t = mtp::thumbnail(dir + FX_T("\\") + name);
        std::printf("  a picture of %lld bytes: thumbnail %zu bytes, %016llx\n", (long long)e.size, t.size(),
                    (unsigned long long)fnv(t.data(), t.size()));
    } else if (verb == "download-first" || verb == "read-first") {
        const PathStr dir = dev_path(arg(1));
        Entry         e{};
        const PathStr name = first_file(dir, e, [](const Entry& x, const PathStr&) { return x.size > 0 && x.size <= (48ll << 20); });
        if (name.empty()) {
            std::printf("  no file there\n");
            return;
        }
        const PathStr src = dir + FX_T("\\") + name;
        if (verb == "download-first") {
            mtp::Control c  = control();
            const bool   ok = mtp::download(src, widen(arg(2)), c, error);
            std::printf("  a file of %lld bytes: %s \"%s\", progress %llu\n", (long long)e.size, ok ? "ok" : "failed",
                        narrow(error).c_str(), (unsigned long long)g_progress);
            print_local(widen(arg(2)), e.mtime);
        } else {
            auto r = mtp::open_reader(src, error);
            if (!r) {
                std::printf("  no reader: \"%s\"\n", narrow(error).c_str());
                return;
            }
            const uint64_t size = r->size();
            std::printf("  a file of %lld bytes: reader says %llu\n", (long long)e.size, (unsigned long long)size);
            const uint64_t at[] = { 0, size / 2, size > 10 ? size - 10 : 0, size };
            for (uint64_t o : at) {
                std::vector<uint8_t> buf(4096);
                uint32_t             got = 0;
                const bool           ok  = r->read(o, buf.data(), (uint32_t)buf.size(), got);
                std::printf("  read at %s: %s, %u bytes, %016llx\n", o == 0 ? "start" : o == size ? "end" : o == size / 2 ? "middle" : "tail",
                            ok ? "ok" : "failed", (unsigned)got, (unsigned long long)fnv(buf.data(), got));
            }
        }
    } else if (verb == "mkdir" || verb == "mkfile") {
        const bool ok = verb == "mkdir" ? mtp::make_folder(dev_path(arg(1)), widen(arg(2)), made, error)
                                        : mtp::make_file(dev_path(arg(1)), widen(arg(2)), made, error);
        std::printf("  %s \"%s\" -> \"%s\"\n", ok ? "ok" : "failed", narrow(error).c_str(), made.empty() ? "" : shown(made).c_str());
    } else if (verb == "rename") {
        const bool ok = mtp::rename(dev_path(arg(1)), widen(arg(2)), made, error);
        std::printf("  %s \"%s\" -> \"%s\"\n", ok ? "ok" : "failed", narrow(error).c_str(), made.empty() ? "" : shown(made).c_str());
    } else if (verb == "remove") {
        // Only ever the harness's own: a path with its folder's name in it.
        if (arg(1).find("filo-mtp-test") == std::string::npos) {
            std::printf("  refused: not the test's own folder\n");
            return;
        }
        const bool ok = mtp::remove(dev_path(arg(1)), error);
        std::printf("  %s \"%s\"\n", ok ? "ok" : "failed", narrow(error).c_str());
    } else if (verb == "upload") {
        mtp::Control c  = control();
        const bool   ok = mtp::upload(widen(arg(1)), dev_path(arg(2)), widen(arg(3)), c, made, error);
        std::printf("  %s \"%s\" -> \"%s\", progress %llu\n", ok ? "ok" : "failed", narrow(error).c_str(),
                    made.empty() ? "" : shown(made).c_str(), (unsigned long long)g_progress);
    } else if (verb == "upload-stop") {
        // An upload given up once `arg 4` bytes have gone (tools/mtp-usb-test).
        mtp::Control   c    = control();
        const uint64_t stop = (uint64_t)std::atoll(arg(4).c_str());
        c.keep_going        = [stop] { return g_progress < stop; };
        const bool ok = mtp::upload(widen(arg(1)), dev_path(arg(2)), widen(arg(3)), c, made, error);
        std::printf("  %s \"%s\", stopped %s\n", ok ? "ok" : "failed", narrow(error).c_str(),
                    g_progress < stop ? "early" : "past the mark");
    } else if (verb == "download") {
        mtp::Control c = control();
        mtp::Info    i;
        mtp::stat(dev_path(arg(1)), i);
        const bool ok = mtp::download(dev_path(arg(1)), widen(arg(2)), c, error);
        std::printf("  %s \"%s\", progress %llu\n", ok ? "ok" : "failed", narrow(error).c_str(), (unsigned long long)g_progress);
        print_local(widen(arg(2)), i.mtime);
    } else if (verb == "copy" || verb == "move") {
        mtp::Control c  = control();
        const bool   ok = verb == "copy" ? mtp::copy_on(dev_path(arg(1)), dev_path(arg(2)), widen(arg(3)), c, made, error)
                                         : mtp::move_on(dev_path(arg(1)), dev_path(arg(2)), widen(arg(3)), c, made, error);
        std::printf("  %s \"%s\" -> \"%s\", progress %llu\n", ok ? "ok" : "failed", narrow(error).c_str(),
                    made.empty() ? "" : shown(made).c_str(), (unsigned long long)g_progress);
    } else if (verb == "same") {
        std::printf("  same storage %d, moves itself %d\n", (int)mtp::same_storage(dev_path(arg(1)), dev_path(arg(2))),
                    (int)mtp::moves_itself(dev_path(arg(1)), dev_path(arg(2))));
    } else
        std::printf("  (no such verb)\n");
}

} // namespace

int main(int argc, char** argv)
{
    listing_init();
    std::atomic<int> changes{ 0 }, folders{ 0 };
    mtp::start([&] { ++changes; }, [&](const PathStr&) { ++folders; });
    // Until a device is ready with a storage to show (a locked phone has none).
    bool    found = false, asked = false;
    PathStr said;
    for (int i = 0; i < 300 && !found; ++i) {
        for (const mtp::Device& d : mtp::devices()) {
            if (!found && d.ready && !d.storages.empty()) {
                g_dev = d;
                found = true;
            }
            // (One held by a program that can be asked to let go: asked.)
            if (!found && d.asks && !d.key.empty() && !asked) {
                asked = true;
                std::printf("waiting: it can be asked for\n");
                mtp::take(d.key);
            }
            // (Why one shows nothing meanwhile: locked, held by another program.)
            if (!found && !d.note.empty() && d.note != said) {
                said = d.note;
                std::printf("waiting: \"%s\"\n", narrow(said).c_str());
            }
        }
        if (!found)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (!found) {
        std::printf("no device is ready (plugged in, unlocked, set to File transfer?)\n");
        mtp::shutdown();
        return 2;
    }
    for (int i = 1; i < argc; ++i) {
        std::string line = argv[i];
        std::printf("== %s\n", line.c_str());
        std::fflush(stdout);
        run(fields(line));
        std::fflush(stdout);
    }
    mtp::shutdown();
    return 0;
}

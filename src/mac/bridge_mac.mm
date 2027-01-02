// What src/bridge.cpp asks of the system (src/bridge_os.h) on macOS: being the
// one Filo, the places there are to browse from, and a file opened as the
// Finder opens it.
//
// One Filo for every window. The system itself keeps an application to one
// process when it is started from the Finder or the Dock, and hands a folder
// "opened with" Filo to the one that runs (the host's open-file hook). Filo's
// own program started again by its path -- from a terminal, or with a folder
// on its command line -- is a second process: as on Linux the first listens
// on a socket of its own, and one started after it writes the folder it was
// asked for there and ends. "--instance=<name>" is a Filo of its own.
#include "src/bridge_os.h"
#include "src/work.h"

#include "src/mac/mac.h"
#include "src/devclip.h"
#include "src/ops.h"
#include "src/posix/bin_posix.h"
#include "src/posix/drive_posix.h"
#include "src/posix/os_posix.h"

#include "src/bridge.h"

#include "dil/platform/dil_platform.h"
#include "dil/runtime/dil.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_flick.h"
#include "dil/runtime/dil_input.h"
#include "dil/runtime/dil_keycodes.h"
#include "dil/runtime/dil_log.h"
#include "dil/runtime/dil_windows.h"

#import <AppKit/AppKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

#include <crt_externs.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

// The volumes' coming and going, as the workspace says them (its own
// notification centre, on the main thread).
@interface FiloVolumeListener : NSObject
- (void)volumesChanged:(NSNotification*)note;
@end

namespace fx {
namespace ops {
void clip_watch();   // (below: the clipboard looked at from then on)
}
namespace bridge {
namespace sys {

namespace {

const auto g_process_start = std::chrono::steady_clock::now();

PathStr g_instance;          // "--instance=<name>"
int     g_listen_fd = -1;    // the socket this Filo, the first, is asked on
int     g_wake[2]   = { -1, -1 };
std::atomic<bool> g_served{ false };   // the listening thread has ended
Events      g_events;
std::mutex  g_events_m;
bool        g_listening = false;
std::vector<std::string> g_asked_early;   // asked for before listen(): handed over by it

void close_on_exec(int fd) { ::fcntl(fd, F_SETFD, FD_CLOEXEC); }

// In the user's own temporary folder (one a user, nobody else's to enter).
PathStr socket_path()
{
    PathStr dir = os::env("TMPDIR");
    struct stat st;
    while (dir.size() > 1 && dir.back() == '/')
        dir.pop_back();
    if (dir.empty() || dir[0] != '/' || ::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        // No folder of the user's own named: one in /tmp, which is everyone's --
        // a folder, not a link, the user's, closed to the others (as on Linux:
        // src/linux/bridge_linux.cpp). Where it cannot be had there is no
        // socket ("": this Filo is one of its own).
        dir = "/tmp/filo-" + std::to_string((unsigned long)::getuid());
        ::mkdir(dir.c_str(), 0700);
        if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid() || (st.st_mode & 077) != 0)
            return PathStr();
    }
    PathStr name = "filo-" + std::to_string((unsigned long)::getuid());
    for (const char c : g_instance)
        name += isalnum((unsigned char)c) || c == '-' || c == '_' ? c : '_';
    if (!g_instance.empty())
        name.insert(name.size() - g_instance.size(), "-");
    return dir + "/" + name + ".sock";
}

bool fill(sockaddr_un& addr, const PathStr& path)
{
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof addr.sun_path)
        return false;
    memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    return true;
}

void asked(const std::string& path)
{
    dil::post([path] {
        void (*open)(const std::string&) = nullptr;
        {
            std::lock_guard<std::mutex> g(g_events_m);
            if (!g_listening) {
                g_asked_early.push_back(path);
                return;
            }
            open = g_events.open;
        }
        if (open)
            open(path);
    });
}

void serve()
{
    for (;;) {
        pollfd fds[2] = { { g_listen_fd, POLLIN, 0 }, { g_wake[0], POLLIN, 0 } };
        if (::poll(fds, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (fds[1].revents)
            break;
        const int c = ::accept(g_listen_fd, nullptr, nullptr);
        if (c < 0)
            continue;
        close_on_exec(c);
        // One message a connection: the folders, to the other end's close. (As
        // long as a command line gets: cut short, its last name was another's.)
        std::string text;
        char        buf[4096];
        pollfd      one = { c, POLLIN, 0 };
        while (text.size() < (8u << 20) && ::poll(&one, 1, 2000) > 0) {
            const ssize_t n = ::read(c, buf, sizeof buf);
            if (n <= 0)
                break;
            text.append(buf, (size_t)n);
        }
        const char ack = 1;
        (void)!::write(c, &ack, 1);
        ::close(c);
        asked(text);
        // (The second Filo was in front for a moment: this one comes forward.)
        dispatch_async(dispatch_get_main_queue(), ^{
            [NSApp activateIgnoringOtherApps:YES];
        });
    }
    g_served = true;
}

void say_devices()
{
    void (*devices)() = nullptr;
    {
        std::lock_guard<std::mutex> g(g_events_m);
        if (g_listening)
            devices = g_events.devices;
    }
    if (devices)
        devices();
}

FiloVolumeListener* g_volume_listener = nil;

// Whether `path` was an argument of this process's own start (each counted once).
bool from_command_line(const std::string& path)
{
    static std::vector<std::string> args = [] {
        std::vector<std::string> out;
        const int* const         argc = ::_NSGetArgc();
        char*** const            argv = ::_NSGetArgv();
        char                     whole[PATH_MAX];
        for (int i = 1; argc && argv && *argv && i < *argc; ++i)
            if ((*argv)[i][0] != '-')
                out.push_back(::realpath((*argv)[i], whole) ? whole : (*argv)[i]);
        return out;
    }();
    char              whole[PATH_MAX];
    const std::string real = ::realpath(path.c_str(), whole) ? whole : path;
    for (size_t i = 0; i < args.size(); ++i)
        if (args[i] == real) {
            args.erase(args.begin() + (ptrdiff_t)i);
            return true;
        }
    return false;
}

} // namespace

void name_instance(const PathStr& name) { g_instance = name; }

bool be_the_instance(const std::function<std::string()>& path)
{
    const PathStr at = socket_path();
    sockaddr_un   addr;
    if (!fill(addr, at))
        return true;   // (no socket to be asked on: a Filo of its own)
    ::signal(SIGPIPE, SIG_IGN);
    for (int tries = 0; tries < 3; ++tries) {
        // Is one up? It takes the folder, and this one ends.
        const int c = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (c < 0)
            return true;
        close_on_exec(c);
        if (::connect(c, (const sockaddr*)&addr, sizeof addr) == 0) {
            const std::string text = path();
            os::write_all(c, text.data(), text.size());
            ::shutdown(c, SHUT_WR);
            char   ack = 0;
            pollfd one = { c, POLLIN, 0 };
            if (::poll(&one, 1, 5000) > 0)
                (void)!::read(c, &ack, 1);
            ::close(c);
            if (ack == 1)
                return false;
            // (It took the connection and never answered: taken as gone.)
        } else
            ::close(c);
        // None: this one is it. A socket file left by a Filo that was killed
        // is in the way of bind(); only the one that holds the lock beside it
        // may take it away, so two started at once do not both think so.
        const int lock = ::open((at + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (lock < 0)
            return true;
        struct flock fl{};
        fl.l_type   = F_WRLCK;
        fl.l_whence = SEEK_SET;
        if (::fcntl(lock, F_SETLK, &fl) != 0) {
            ::close(lock);   // another is coming up: asked again in a moment
            os::sleep_ms(100);
            continue;
        }
        ::unlink(at.c_str());
        const int s = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (s < 0 || ::bind(s, (const sockaddr*)&addr, sizeof addr) != 0 || ::listen(s, 16) != 0 || ::pipe(g_wake) != 0) {
            if (s >= 0)
                ::close(s);
            ::close(lock);
            return true;
        }
        close_on_exec(s);
        close_on_exec(g_wake[0]);
        close_on_exec(g_wake[1]);
        // (The lock is held for as long as this Filo runs: its handle is never closed.)
        g_listen_fd = s;
        work::run("bridge_mac: be_the_instance", [] { serve(); });
        return true;
    }
    return true;
}

void listen(const Events& e)
{
    std::vector<std::string> early;
    {
        std::lock_guard<std::mutex> g(g_events_m);
        g_events    = e;
        g_listening = true;
        early.swap(g_asked_early);
    }
    for (const std::string& p : early)
        if (e.open)
            e.open(p);
    // A folder "opened with" Filo in the Finder, dropped on its Dock icon, or
    // `open -a Filo <folder>`: the system hands it to the Filo that runs.
    dil::platform::set_open_file_hook([](const std::string& path) {
        // (The host hands over what was on this process's own command line
        // too: Filo's own start has opened that already.)
        if (from_command_line(path))
            return;
        // Several opened at once come one after the other: taken together, so
        // the files of one folder share its window.
        static std::vector<std::string> handed;
        handed.push_back(path);
        if (handed.size() > 1)
            return;
        dil::post([] {
            std::vector<std::string> paths;
            paths.swap(handed);
            // Filo started for them: the first folder goes into the window the
            // start made, where that is the only one -- not into a second
            // beside it. (Once: the next ones would each take its place.)
            static bool            taken = false;
            const std::vector<int> panes = open_panes();
            const bool             into  = !taken && since_process_ms() < 5000 && panes.size() == 1;
            taken                        = true;
            open_paths(paths, into ? panes[0] : -1);
        });
    });
    // What the trash holds changed (Filo's own doing, or another program's).
    bin::on_changed([] {
        void (*said)() = nullptr;
        {
            std::lock_guard<std::mutex> g(g_events_m);
            if (g_listening)
                said = g_events.bin;
        }
        if (said)
            said();
    });
    // Quit, the Dock's Quit, a logout: the system ends the process once every
    // window agreed to close, and main() never gets Application::run() back.
    dil::windows::set_before_quit([] { ended(); });
    start_drive();
}

// A volume mounted, let go or renamed: the workspace says each. Told a moment
// later (one stick is several notices), on the frame thread, once for them all.
void listen_broadcasts()
{
    if (g_volume_listener)
        return;
    g_volume_listener          = [[FiloVolumeListener alloc] init];
    NSNotificationCenter* said = NSWorkspace.sharedWorkspace.notificationCenter;
    for (NSNotificationName name in @[ NSWorkspaceDidMountNotification, NSWorkspaceDidUnmountNotification, NSWorkspaceDidRenameVolumeNotification ])
        [said addObserver:g_volume_listener selector:@selector(volumesChanged:) name:name object:nil];
}

// (No volume is held by a watch here -- src/mac/watch_mac.cpp -- so none is
// listened to for being asked to go.)
void listen_clipboard() { ops::clip_watch(); }
void watch_volumes() {}

void stop_listening()
{
    {
        std::lock_guard<std::mutex> g(g_events_m);
        g_listening = false;
        g_events    = Events();
    }
    if (g_volume_listener) {
        [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:g_volume_listener];
        g_volume_listener = nil;
    }
    if (g_listen_fd < 0)
        return;
    const char one = 1;
    (void)!::write(g_wake[1], &one, 1);
    for (int i = 0; i < 100 && !g_served; ++i)
        os::sleep_ms(10);
    ::close(g_listen_fd);
    g_listen_fd = -1;
    const PathStr at = socket_path();
    if (!at.empty())
        ::unlink(at.c_str());
}

// ---- this process ------------------------------------------------------------------

double since_process_ms()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_process_start).count();
}

// (A folder a program stands in cannot be unmounted with its volume. One
// started from the Finder stands in "/" already.)
PathStr leave_start_folder()
{
    char    buf[4096];
    PathStr was = ::getcwd(buf, sizeof buf) ? PathStr(buf) : PathStr();
    if (::chdir("/") != 0)
        dil::log_info("filo", "the start folder could not be left");
    return was;
}

PathStr home_path()
{
    const PathStr home = os::known_folder(os::Folder::Home);
    return home.empty() ? PathStr("/") : home;
}

// ---- places ------------------------------------------------------------------------

void enumerate_shares(const PathStr& server, Listing& out)
{
    out.dir = server;
    out.entries.clear();
    out.names.clear();
    out.dirs = out.files = 0;
    out.bytes = 0;
    out.error = os::err::not_supported;
}

// The startup volume, and every other the Finder would list: a disk, a stick,
// a disk image, a share (not the system's own beside them: its data volume,
// Preboot, the automounter's).
std::vector<PathStr> roots()
{
    std::vector<PathStr> out{ "/" };
    for (const mac::Volume& v : mac::volumes()) {
        if (v.at == "/" || !v.browse || v.type == "devfs" || v.type == "autofs")
            continue;
        bool had = false;
        for (const PathStr& r : out)
            had = had || r == v.at;
        if (!had)
            out.push_back(v.at);
    }
    return out;
}

bool drive_facts(const PathStr& root, PathStr& label, bool& sized, uint64_t& avail, uint64_t& total)
{
    label = mac::disk_facts(root).name;
    if (label.empty() && root != "/") {
        PathStr r = root;
        while (r.size() > 1 && r.back() == '/')
            r.pop_back();
        label = r.substr(r.find_last_of('/') + 1);
    }
    struct statfs fs;
    sized = ::statfs(root.c_str(), &fs) == 0 && fs.f_blocks > 0;
    if (sized) {
        avail = (uint64_t)fs.f_bavail * (uint64_t)fs.f_bsize;
        total = (uint64_t)fs.f_blocks * (uint64_t)fs.f_bsize;
    }
    return true;
}

PathStr root_label(const PathStr&, const PathStr& name) { return name; }

// "PNG image": the system's name for a kind of file, in the user's language
// (its uniform type's description), by the extension alone. One it does not
// know is "XYZ file", by the extension's own letters.
PathStr type_name(const PathStr& key, bool dir)
{
    @autoreleasepool {
        auto said = [](UTType* type) -> PathStr {
            NSString* text = type.localizedDescription;
            if (!text.length)
                return PathStr();
            // (The system writes "folder", "text document": a kind starts with a capital here.)
            NSString* first = [[text substringToIndex:1] localizedUppercaseString];
            return PathStr([[first stringByAppendingString:[text substringFromIndex:1]] UTF8String]);
        };
        if (dir) {
            const PathStr folder = said(UTTypeFolder);
            return folder.empty() ? PathStr("Folder") : folder;
        }
        if (key.size() < 2 || key[0] != '.')
            return "File";
        NSString* ext = [NSString stringWithUTF8String:key.c_str() + 1];
        if (ext.length) {
            UTType* type = [UTType typeWithFilenameExtension:ext];
            // (One the system made up for an extension it does not know has no words.)
            if (type && !type.dynamic) {
                const PathStr known = said(type);
                if (!known.empty())
                    return known;
            }
        }
        PathStr upper = key.substr(1);
        os::upper(upper);
        return upper + " file";
    }
}

// ---- opening ------------------------------------------------------------------------

// As the Finder opens it: a document in its program, a program started, a
// folder that is a package (an application) as what it is.
void shell_open(const PathStr& file, const PathStr&)
{
    const PathStr path = file;
    dispatch_async(dispatch_get_main_queue(), ^{
        @autoreleasepool {
            NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
            if (!url)
                return;
            [NSWorkspace.sharedWorkspace openURL:url
                                   configuration:[NSWorkspaceOpenConfiguration configuration]
                               completionHandler:^(NSRunningApplication*, NSError* error) {
                                   if (error)
                                       dil::log_info("filo", "open: %s: %s", path.c_str(), error.localizedDescription.UTF8String);
                               }];
        }
    });
}

// (A shortcut file is Windows'; a link here is the file system's own, and is
// followed by it. The Finder's alias files are opened as the Finder opens them.)
PathStr link_target(const PathStr&) { return PathStr(); }

// The system's own panel, on the main thread; the caller (never that thread) waits.
PathStr pick_folder(void*, const Char* title, const PathStr& dir)
{
    struct Wait
    {
        std::mutex              m;
        std::condition_variable cv;
        bool                    done = false;
        PathStr                 picked;
    };
    auto              w = std::make_shared<Wait>();
    const std::string t = title ? title : "";
    const PathStr     d = dir;
    dispatch_async(dispatch_get_main_queue(), ^{
        @autoreleasepool {
            NSOpenPanel* panel            = [NSOpenPanel openPanel];
            panel.canChooseDirectories    = YES;
            panel.canChooseFiles          = NO;
            panel.canCreateDirectories    = YES;
            panel.allowsMultipleSelection = NO;
            if (!t.empty())
                panel.message = [NSString stringWithUTF8String:t.c_str()];
            if (!d.empty())
                panel.directoryURL = [NSURL fileURLWithPath:[NSString stringWithUTF8String:d.c_str()] isDirectory:YES];
            [panel beginWithCompletionHandler:^(NSModalResponse answer) {
                std::lock_guard<std::mutex> g(w->m);
                if (answer == NSModalResponseOK && panel.URL.fileSystemRepresentation)
                    w->picked = panel.URL.fileSystemRepresentation;
                w->done = true;
                w->cv.notify_all();
            }];
        }
    });
    std::unique_lock<std::mutex> lock(w->m);
    w->cv.wait(lock, [&] { return w->done; });
    return w->picked;
}

void set_text_render(int) {}

// A mouse's wheel says lines here, not notches, and the Mouse settings'
// scrolling speed (and the system's acceleration) is already in the number:
// a row for each, as a list of the Finder's moves. (A trackpad's points come
// as 40 to a notch -- dil_desktop_cocoa.mm -- so 40 points of the fingers are
// a row too.)
void follow_wheel()
{
    dil::set_wheel_lines_hook(+[]() -> float { return 1.0f; });
}

// ---- windows and keys ---------------------------------------------------------------

// (A window is known here by DIL's own.)
void* native_window(const void* window) { return const_cast<void*>(window); }
// (last_used(): src/posix/windows_posix.cpp. to_screen() is asked for the
// system's own menu alone, which only Windows has.)
bool  to_screen(void*, double, double, int&, int&) { return false; }

// The keys a drop is told by, as the Finder has them: Command moves (where
// Windows has Shift), Option copies (where Windows has Ctrl). DIL names
// Command "Control" (a shortcut written Ctrl+C is Command+C here) and Option
// "Alt".
bool shift_down() { return (dil::input::held_modifiers_app() & dil::keys::ControlModifier) != 0; }
bool ctrl_down() { return (dil::input::held_modifiers_app() & dil::keys::AltModifier) != 0; }

} // namespace sys
} // namespace bridge

// ---- the files on the clipboard (src/ops.h) ------------------------------------------
//
// The system's own pasteboard: each file as its URL, which is what the Finder
// puts there and takes. The Finder has no cut -- it copies, and moves at the
// paste when asked to -- so a cut is a kind of Filo's own beside the files:
// pasted in Filo it moves, pasted anywhere else it is a copy.
//
// The pasteboard tells a program nothing when it changes hands: its count is
// looked at every so often, and a change said then.

namespace ops {

namespace {

NSPasteboardType const kCut = @"io.github.riozebratubo.filo.cut";

NSInteger        g_clip_seen = -1;   // the pasteboard's own count when last looked at
dil::TimerHandle g_clip_watch;

void clip_said()
{
    dil::post([] {
        void (*changed)() = nullptr;
        {
            std::lock_guard<std::mutex> g(bridge::sys::g_events_m);
            if (bridge::sys::g_listening)
                changed = bridge::sys::g_events.clipboard;
        }
        if (changed)
            changed();
    });
}

// Looked at again: a change said.
void clip_look()
{
    const NSInteger now = NSPasteboard.generalPasteboard.changeCount;
    if (now == g_clip_seen)
        return;
    g_clip_seen = now;
    clip_said();
}

} // namespace

namespace {

// Looked at often only while a window of Filo's has the keyboard (Paste is
// nobody's to press otherwise; clip_serial() looks by itself whenever it is
// asked): a Filo left behind other programs woke up every 700 ms for nothing.
// (Behind other programs it is looked for again only twice a minute: the
// window that takes the keyboard says so itself -- clip_wake() -- and this is
// only for a say that never came.)
void clip_tick()
{
    const bool ours = dil::windows::app_active();
    if (ours)
        clip_look();
    g_clip_watch.cancel();
    g_clip_watch = dil::after(ours ? 700 : 30000, [] { clip_tick(); });
}

bool g_clip_on = false;   // clip_watch() has begun it

} // namespace

void clip_wake()
{
    if (g_clip_on)
        clip_tick();
}

// (bridge_os.h's listen_clipboard(): from here on the clipboard is watched.)
void clip_watch()
{
    g_clip_seen = NSPasteboard.generalPasteboard.changeCount;
    g_clip_on   = true;
    clip_tick();
}

bool clip_set(const std::vector<PathStr>& paths, bool cut)
{
    if (paths.empty())
        return false;
    @autoreleasepool {
        NSMutableArray<NSURL*>* urls = [NSMutableArray arrayWithCapacity:paths.size()];
        for (const PathStr& p : paths) {
            NSString* s = [NSString stringWithUTF8String:p.c_str()];
            if (s)
                [urls addObject:[NSURL fileURLWithPath:s]];
        }
        if (urls.count == 0)
            return false;
        NSPasteboard* pb = NSPasteboard.generalPasteboard;
        [pb clearContents];
        if (![pb writeObjects:urls])
            return false;
        if (cut) {
            [pb addTypes:@[ kCut ] owner:nil];
            [pb setString:@"1" forType:kCut];
        }
        clip_look();
        return true;
    }
}

bool clip_get(std::vector<PathStr>& paths, bool& cut)
{
    paths.clear();
    cut = false;
    @autoreleasepool {
        NSPasteboard*   pb    = NSPasteboard.generalPasteboard;
        NSArray<NSURL*>* urls = [pb readObjectsForClasses:@[ NSURL.class ] options:@{ NSPasteboardURLReadingFileURLsOnlyKey : @YES }];
        for (NSURL* u in urls)
            if (u.fileSystemRepresentation)
                paths.push_back(u.fileSystemRepresentation);
        cut = !paths.empty() && [pb availableTypeFromArray:@[ kCut ]] != nil;
        return !paths.empty();
    }
}

bool clip_has_files()
{
    if (devclip::on_clipboard())   // (a phone's items: Filo's own)
        return true;
    @autoreleasepool {
        return [NSPasteboard.generalPasteboard canReadObjectForClasses:@[ NSURL.class ]
                                                               options:@{ NSPasteboardURLReadingFileURLsOnlyKey : @YES }];
    }
}

void clip_clear()
{
    [NSPasteboard.generalPasteboard clearContents];
    clip_look();
}

uint32_t clip_serial()
{
    clip_look();
    return (uint32_t)NSPasteboard.generalPasteboard.changeCount;
}

void  set_clip_window(void*) {}
void* clip_window() { return nullptr; }

} // namespace ops
} // namespace fx

@implementation FiloVolumeListener
- (void)volumesChanged:(NSNotification*)note
{
    (void)note;
    // (What is kept of each volume's disk is asked again.)
    fx::mac::volumes_changed();
    static uint64_t serial = 0;
    const uint64_t  mine   = ++serial;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(300 * NSEC_PER_MSEC)), dispatch_get_main_queue(), ^{
        if (mine == serial)
            dil::post([] { fx::bridge::sys::say_devices(); });
    });
}
@end

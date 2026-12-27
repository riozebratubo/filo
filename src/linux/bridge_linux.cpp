// What src/bridge.cpp asks of the system (src/bridge_os.h) on Linux: being the
// one Filo, the places there are to browse from, and a file opened as the
// desktop opens it.
//
// One Filo for every window: the first to start listens on a socket of its
// own in the user's runtime folder; one started after it writes the folder it
// was asked for there and ends. (DIL's own single instance, the desktop's
// org.freedesktop.Application, hands over files only: a second Filo started
// with nothing asks for a window too, and "--instance=<name>" is a Filo of its
// own.)
#include "src/bridge_os.h"

#include "src/posix/bin_posix.h"
#include "src/linux/mime_linux.h"
#include "src/jobs.h"
#include "src/ops.h"
#include "src/props.h"

#include "src/posix/os_posix.h"

#include "src/bridge.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_after.h"
#include "dil/support/linux/dil_desktop_linux.h"
#include "dil/runtime/dil_grab.h"
#include "dil/runtime/dil_input.h"
#include "dil/runtime/dil_keycodes.h"
#include "dil/runtime/dil_log.h"
#include "dil/runtime/dil_pick.h"
#include "dil/runtime/dil_screen.h"
#include "dil/runtime/dil_windows.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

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

PathStr socket_path()
{
    PathStr dir = os::env("XDG_RUNTIME_DIR");
    struct stat st;
    if (dir.empty() || dir[0] != '/' || ::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
        dir = "/tmp";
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
    if (path.size() >= sizeof addr.sun_path)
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
        const int c = ::accept4(g_listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
        if (c < 0)
            continue;
        // One message a connection: the folder, to the other end's close.
        std::string text;
        char        buf[4096];
        pollfd      one = { c, POLLIN, 0 };
        while (text.size() < 65536 && ::poll(&one, 1, 2000) > 0) {
            const ssize_t n = ::read(c, buf, sizeof buf);
            if (n <= 0)
                break;
            text.append(buf, (size_t)n);
        }
        const char ack = 1;
        (void)!::write(c, &ack, 1);
        ::close(c);
        asked(text);
    }
    g_served = true;
}

} // namespace

void name_instance(const PathStr& name) { g_instance = name; }

bool be_the_instance(const std::function<std::string()>& path)
{
    const PathStr at = socket_path();
    sockaddr_un   addr;
    if (!fill(addr, at))
        return true;   // (no socket to be asked on: a Filo of its own)
    for (int tries = 0; tries < 3; ++tries) {
        // Is one up? It takes the folder, and this one ends.
        const int c = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (c < 0)
            return true;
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
        const int s = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (s < 0 || ::bind(s, (const sockaddr*)&addr, sizeof addr) != 0 || ::listen(s, 16) != 0 || ::pipe2(g_wake, O_CLOEXEC) != 0) {
            if (s >= 0)
                ::close(s);
            ::close(lock);
            return true;
        }
        // (The lock is held for as long as this Filo runs: its handle is never closed.)
        g_listen_fd = s;
        std::thread(&serve).detach();
        return true;
    }
    return true;
}

namespace {

void shoot(const PathStr& file)
{
    dil::Item* w = const_cast<dil::Item*>(front_window_item());
    if (!w) {
        dil::log_info("filo", "shot: no window");
        return;
    }
    dil::grab_to_file(*w, file, w->frame.w, w->frame.h,
                      [file](bool ok) { dil::log_info("filo", "shot: %s %s", file.c_str(), ok ? "written" : "failed"); });
}

// For looking at a build from a script (a desktop that lets no program
// picture or type into another's window has no other way):
// FILO_SHOT=<file.png>: a picture of the front window FILO_SHOT_MS (3000)
// after the start. FILO_DRIVE="step;step;...": the steps one after the other,
// each on the frame thread, of
//   wait:<ms>  go:<path>  up  back  filter:<text>  deep:<0|1>  partial:<0|1>
//   sort:<column>  view:<n>  activate:<row>  pick:<row>  open:<path>
//   window:<path>  hash  shot:<file.png>  shotof:<window title>=<file.png>
// on the window in front; and what changes the disk, by path:
//   copypath:<p>  cutpath:<p>  paste  pastein:<folder>  delpath:<p> (for good)
//   trashpath:<p>  restore:<row>  purge:<row>  restorewhole  emptybin (in the trash shown)
//   dragat:<x>,<y>  drop:<x>,<y>=<p>|<p> (another program's drag over the window, in its px)
//   renamepath:<p>=<name>  newfolder  newfile  undo  undoyes  redo
//   answer:<n> (the conflict window's)  failanswer:<n> (the failure window's)
//   zip:<row>  unzip:<row>,<how>  renmany:<from>=<to>|...
//   jobs (the progress window)  pause:<job>  go-on:<job>  cancel:<job>  resume:<job>
//   props:<p>  propset:<bits on>,<bits off>,<owner>,<group>,<inside 0|1> (octal bits)
// FILO_FAIL_ANSWERS="1,2": the failure window's answers given unasked, in turn;
// FILO_HELPER_VIA=direct: the helper for administrator rights started without
// asking for them (it can then do no more than Filo itself).
void start_drive()
{
    PathStr script = os::env("FILO_DRIVE");
    const PathStr shot = os::env("FILO_SHOT");
    if (!shot.empty())
        script = "wait:" + (os::env_set("FILO_SHOT_MS") ? os::env("FILO_SHOT_MS") : PathStr("3000")) + ";shot:" + shot +
                 (script.empty() ? "" : ";" + script);
    if (script.empty())
        return;
    std::thread([script] {
        size_t at = 0;
        while (at <= script.size()) {
            const size_t  end  = std::min(script.find(';', at), script.size());
            const PathStr step = script.substr(at, end - at);
            at                 = end + 1;
            const size_t  col  = step.find(':');
            const PathStr verb = step.substr(0, col);
            const PathStr arg  = col == PathStr::npos ? PathStr() : step.substr(col + 1);
            if (verb == "wait") {
                os::sleep_ms((unsigned)atoi(arg.c_str()));
                continue;
            }
            if (verb.empty())
                continue;
            dil::post([verb, arg] {
                const std::vector<int> panes = open_panes();
                int                    pane  = panes.empty() ? -1 : panes.back();
                const int              slot  = front_slot();
                (void)slot;
                const int n = atoi(arg.c_str());
                dil::log_info("filo", "drive: %s %s", verb.c_str(), arg.c_str());
                if (verb == "shot")
                    shoot(arg);
                else if (verb == "shotof") {   // <a window's title>=<file.png>: one that is not a browser's
                    const size_t eq = arg.rfind('=');
                    dil::Item*   w  = eq == PathStr::npos ? nullptr : dil::windows::find(arg.substr(0, eq));
                    if (!w)
                        dil::log_info("filo", "shotof: no such window");
                    else {
                        const PathStr file = arg.substr(eq + 1);
                        dil::grab_to_file(*w, file, w->frame.w, w->frame.h, [file](bool ok) {
                            dil::log_info("filo", "shot: %s %s", file.c_str(), ok ? "written" : "failed");
                        });
                    }
                }
                else if (verb == "window")
                    request_window(arg);
                else if (pane < 0)
                    dil::log_info("filo", "drive: no window");
                else if (verb == "go")
                    go(pane, arg);
                else if (verb == "up")
                    up(pane);
                else if (verb == "back")
                    back(pane);
                else if (verb == "filter")
                    set_filter(pane, arg);
                else if (verb == "deep")
                    set_deep(pane, n != 0);
                else if (verb == "partial")
                    set_partial(pane, n != 0);
                else if (verb == "sort")
                    sort_by(pane, n);
                else if (verb == "view")
                    set_view(pane, n);
                else if (verb == "activate")
                    activate(pane, n);
                else if (verb == "pick")
                    pick(pane, n, false, false);
                else if (verb == "open")
                    open_path(pane, arg);
                else if (verb == "hash")
                    toggle_hash(pane);
                // What changes the disk: by path, so a step does not depend on a row's place.
                else if (verb == "copypath" || verb == "cutpath") {
                    ops::clip_set({ arg }, verb == "cutpath");
                } else if (verb == "pastein")
                    paste_into(pane, arg);
                else if (verb == "paste")
                    paste(pane);
                else if (verb == "delpath")
                    remove_path(pane, arg, true);
                else if (verb == "trashpath")        // to the trash
                    remove_path(pane, arg, false);
                else if (verb == "restore")          // the row of the trash shown, back where it was
                    restore(pane, { n });
                else if (verb == "purge")            // ...or deleted for good
                    remove(pane, { n }, true);
                else if (verb == "restorewhole")     // the deleted folder shown, whole
                    restore_whole(pane);
                else if (verb == "emptybin")
                    empty_bin(pane);
                // Another program's drag, as the display would say it: over the
                // window at <x>,<y> (its px), and let go there with files.
                else if (verb == "dragat" || verb == "drop") {
                    const size_t            eq   = arg.find('=');
                    const PathStr           spot = arg.substr(0, eq);
                    const dil::Vec2         at((float)atof(spot.c_str()), (float)atof(spot.c_str() + spot.find(',') + 1));
                    const dil::Item*        item = window_item(pane);
                    const dil::WindowOfHook of   = dil::window_of_hook();
                    const dil::WindowState* win  = of && item ? of(item) : nullptr;
                    dil::external_drag_actions(dil::CopyAction | dil::MoveAction | dil::LinkAction, 0);
                    if (verb == "dragat") {
                        if (!dil::external_drag_active())
                            dil::external_drag_enter(at, win);
                        dil::external_drag_move(at, win);
                    } else {
                        std::vector<std::string> files;
                        for (size_t a = eq + 1; eq != PathStr::npos && a <= arg.size();) {
                            const size_t e = std::min(arg.find('|', a), arg.size());
                            files.push_back(arg.substr(a, e - a));
                            a = e + 1;
                        }
                        const bool took = dil::external_drag_drop(at, files, std::string(), win);
                        dil::log_info("filo", "drop: %s", took ? "taken" : "not taken");
                    }
                }
                else if (verb == "openwith") {       // <path>: the programs that open it, into the log
                    struct stat st;
                    const bool  folder = ::stat(arg.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
                    std::string all;
                    for (const std::string& n : open_with_names(arg, folder))
                        all += (all.empty() ? "" : " | ") + n;
                    dil::log_info("filo", "openwith: %s -> %s", arg.c_str(), all.c_str());
                } else if (verb == "openwithrun") {  // <index>,<row>: the row opened with one of them
                    const size_t comma = arg.find(',');
                    open_with(pane, atoi(arg.c_str()), { comma == std::string::npos ? 0 : atoi(arg.c_str() + comma + 1) });
                } else if (verb == "openother") {    // <row>: "Other application..." for it
                    const std::string path = path_of_row(pane, n);
                    open_with_other(pane, { n }, path, row_is_folder(pane, n));
                } else if (verb == "otherfilter")    // <text>: typed into its window
                    open_with_filter(arg);
                else if (verb == "otherpick") {      // <index>,<always 0|1>: one of the list shown
                    const size_t comma = arg.find(',');
                    const bool   ok    = open_with_pick(n, comma != std::string::npos && atoi(arg.c_str() + comma + 1) != 0);
                    dil::log_info("filo", "otherpick: %s, %d shown", ok ? "started" : "not started",
                                  (int)ui::Apps::names().size());
                } else if (verb == "renamepath") {
                    const size_t eq = arg.rfind('=');
                    if (eq != PathStr::npos)
                        rename_path(pane, arg.substr(0, eq), arg.substr(eq + 1));
                } else if (verb == "newfolder" || verb == "newfile")
                    new_item(pane, verb == "newfolder");
                else if (verb == "answer")
                    jobs::answer(n, false);          // the conflict window's
                else if (verb == "failanswer")
                    jobs::fail_answer(n);            // the failure window's
                else if (verb == "props")
                    props::open(pane, { arg });
                else if (verb == "propset") {        // <bits on>,<bits off>,<owner>,<group>,<inside 0|1>
                    std::vector<PathStr> f;
                    for (size_t a = 0; a <= arg.size();) {
                        const size_t e = std::min(arg.find(',', a), arg.size());
                        f.push_back(arg.substr(a, e - a));
                        a = e + 1;
                    }
                    f.resize(5);
                    props::access((int)strtol(f[0].c_str(), nullptr, 8), (int)strtol(f[1].c_str(), nullptr, 8), f[2], f[3]);
                    props::apply(false, "", false, "", false, "", 2, 2, 2, 2, 2, 2, 2, 2, f[4] == "1", -1, -1, -1);
                } else if (verb == "zip")            // the row's item into an archive beside it
                    compress(pane, { n });
                else if (verb == "unzip") {          // <row>,<how>
                    const size_t c = arg.find(',');
                    extract(pane, n, c == PathStr::npos ? 0 : atoi(arg.c_str() + c + 1));
                } else if (verb == "renmany") {      // <from>=<to>|<from>=<to>...: a batch rename's
                    std::vector<std::pair<PathStr, PathStr>> pairs;
                    for (size_t a = 0; a <= arg.size();) {
                        const size_t e  = std::min(arg.find('|', a), arg.size());
                        const size_t eq = arg.find('=', a);
                        if (eq != PathStr::npos && eq < e)
                            pairs.push_back({ arg.substr(a, eq - a), arg.substr(eq + 1, e - eq - 1) });
                        a = e + 1;
                    }
                    ops::rename_many(pairs, [](const std::vector<std::pair<PathStr, PathStr>>& done, bool all) {
                        for (const auto& d : done)
                            dil::log_info("filo", "renamed: %s -> %s", d.first.c_str(), d.second.c_str());
                        dil::log_info("filo", "renamed %d, all: %d", (int)done.size(), all ? 1 : 0);
                    });
                } else if (verb == "resume")
                    jobs::resume_cut(n);             // a cut-off job's row
                else if (verb == "pause")
                    jobs::pause(n, true);
                else if (verb == "go-on")
                    jobs::pause(n, false);
                else if (verb == "cancel")
                    jobs::cancel(n);
                else if (verb == "jobs")
                    jobs::show();
                else if (verb == "undoyes")
                    undo_answer(pane, true);
                else if (verb == "undo")
                    undo(pane);
                else if (verb == "redo")
                    redo(pane);
                else
                    dil::log_info("filo", "drive: no such step");
            });
            os::sleep_ms(60);
        }
    }).detach();
}

} // namespace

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
    start_drive();
}

// A volume mounted or let go: the kernel marks its list of mounts
// (/proc/self/mountinfo) as changed for whoever waits on it, and the list has
// to be read through before it says so again. Told a moment later (one stick
// is several changes), on the frame thread, once for them all.
void listen_broadcasts()
{
    static std::atomic<bool> begun{ false };
    if (begun.exchange(true))
        return;
    std::thread([] {
        const int fd = ::open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            return;
        char buf[4096];
        for (;;) {
            pollfd p = { fd, POLLPRI | POLLERR, 0 };
            if (::poll(&p, 1, -1) < 0 && errno != EINTR)
                break;
            if (!(p.revents & (POLLPRI | POLLERR)))
                continue;
            os::sleep_ms(300);
            ::lseek(fd, 0, SEEK_SET);
            while (::read(fd, buf, sizeof buf) > 0) {
            }
            dil::post([] {
                void (*devices)() = nullptr;
                {
                    std::lock_guard<std::mutex> g(g_events_m);
                    if (g_listening)
                        devices = g_events.devices;
                }
                if (devices)
                    devices();
            });
        }
        ::close(fd);
    }).detach();
}

// (No volume is held by a watch here -- src/linux/watch_linux.cpp -- so none
// is listened to for being asked to go.)
void listen_clipboard() { ops::clip_watch(); }
void watch_volumes() {}

void stop_listening()
{
    {
        std::lock_guard<std::mutex> g(g_events_m);
        g_listening = false;
        g_events    = Events();
    }
    if (g_listen_fd < 0)
        return;
    const char one = 1;
    (void)!::write(g_wake[1], &one, 1);
    for (int i = 0; i < 100 && !g_served; ++i)
        os::sleep_ms(10);
    ::close(g_listen_fd);
    g_listen_fd = -1;
    ::unlink(socket_path().c_str());
}

// ---- this process ------------------------------------------------------------------

double since_process_ms()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_process_start).count();
}

// (A folder a program stands in cannot be unmounted with its volume.)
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

namespace {

// "\040" and its like in /proc/self/mountinfo's paths.
PathStr unescaped(const std::string& s)
{
    PathStr out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 3 < s.size() && isdigit((unsigned char)s[i + 1])) {
            out += (char)strtol(s.substr(i + 1, 3).c_str(), nullptr, 8);
            i += 3;
        } else
            out += s[i];
    }
    return out;
}

struct Mount
{
    PathStr at, type, source;
};

// A /proc file says its size is 0: read to its end.
std::string read_proc(const char* path)
{
    std::string text;
    const int   fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return text;
    char    buf[16384];
    ssize_t n;
    while ((n = ::read(fd, buf, sizeof buf)) > 0)
        text.append(buf, (size_t)n);
    ::close(fd);
    return text;
}

std::vector<Mount> mounts()
{
    std::vector<Mount> out;
    const std::string  text = read_proc("/proc/self/mountinfo");
    size_t             at   = 0;
    while (at < text.size()) {
        const size_t      end  = std::min(text.find('\n', at), text.size());
        const std::string line = text.substr(at, end - at);
        at                     = end + 1;
        // id parent major:minor root mount-point options [optional...] - type source super-options
        std::vector<std::string> f;
        size_t                   i = 0;
        while (i < line.size()) {
            const size_t e = std::min(line.find(' ', i), line.size());
            f.push_back(line.substr(i, e - i));
            i = e + 1;
        }
        size_t dash = 6;
        while (dash < f.size() && f[dash] != "-")
            ++dash;
        if (f.size() < 7 || dash + 2 >= f.size())
            continue;
        Mount m;
        m.at     = unescaped(f[4]);
        m.type   = f[dash + 1];
        m.source = unescaped(f[dash + 2]);
        out.push_back(std::move(m));
    }
    return out;
}

bool starts(const PathStr& s, const char* pre)
{
    const size_t n = strlen(pre);
    return s.compare(0, n, pre) == 0 && (s.size() == n || s[n] == '/' || pre[n - 1] == '/');
}

// A mount a person put there or plugged in -- not the system's own (/proc,
// /sys, /boot, a snap's image, a container's layers).
bool browsable(const Mount& m)
{
    static const char* const kNot[] = { "proc", "sysfs", "devtmpfs", "devpts", "tmpfs", "cgroup", "cgroup2", "securityfs",
                                        "pstore", "bpf", "debugfs", "tracefs", "configfs", "fusectl", "mqueue", "hugetlbfs",
                                        "autofs", "binfmt_misc", "efivarfs", "squashfs", "overlay", "nsfs", "ramfs",
                                        "rpc_pipefs", "fuse.portal", "fuse.gvfsd-fuse", "fuse.snapfuse", "selinuxfs" };
    for (const char* t : kNot)
        if (m.type == t)
            return false;
    if (m.at == "/")
        return true;
    for (const char* sys : { "/boot", "/proc", "/sys", "/dev", "/snap", "/var/lib", "/var/snap", "/run", "/tmp", "/usr", "/nix" })
        if (starts(m.at, sys) && !starts(m.at, "/run/media") && !starts(m.at, "/run/user"))
            return false;
    if (starts(m.at, "/run/user"))
        return m.at.find("/gvfs/") != PathStr::npos;   // a share the desktop mounted
    return true;
}

} // namespace

std::vector<PathStr> roots()
{
    std::vector<PathStr> out{ "/" };
    for (const Mount& m : mounts()) {
        if (m.at == "/" || !browsable(m))
            continue;
        bool had = false;
        for (const PathStr& r : out)
            had = had || r == m.at;
        if (!had)
            out.push_back(m.at);
    }
    return out;
}

bool drive_facts(const PathStr& root, PathStr& label, bool& sized, uint64_t& avail, uint64_t& total)
{
    // A volume is known by where it is: the desktop mounts one under its own
    // label (/media/<user>/<label>).
    if (root == "/")
        label = "File System";
    else {
        PathStr r = root;
        while (r.size() > 1 && r.back() == '/')
            r.pop_back();
        label = r.substr(r.find_last_of('/') + 1);
    }
    struct statvfs v;
    sized = ::statvfs(root.c_str(), &v) == 0 && v.f_blocks > 0;
    if (sized) {
        avail = (uint64_t)v.f_bavail * v.f_frsize;
        total = (uint64_t)v.f_blocks * v.f_frsize;
    }
    return true;
}

PathStr root_label(const PathStr&, const PathStr& name) { return name; }

// "PNG image": the desktop's name for a kind of file, in the user's language
// (the shared MIME database: src/linux/mime_linux.h), by the extension alone.
// One it does not know is "XYZ file", by the extension's own letters.
PathStr type_name(const PathStr& key, bool dir)
{
    if (dir) {
        const PathStr folder = mime::comment("inode/directory");
        return folder.empty() ? PathStr("Folder") : folder;
    }
    if (key.size() < 2 || key[0] != '.')
        return "File";
    const PathStr known = mime::comment(mime::of_ext(key));
    if (!known.empty())
        return known;
    PathStr ext = key.substr(1);
    os::upper(ext);
    return ext + " file";
}

// ---- opening ------------------------------------------------------------------------

namespace {

std::string file_uri(const PathStr& path)
{
    static const char kHex[] = "0123456789ABCDEF";
    std::string       out    = "file://";
    for (const char ch : path) {
        const unsigned char c = (unsigned char)ch;
        if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~')
            out += ch;
        else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        }
    }
    return out;
}

} // namespace

// Through the desktop's own "open this" (the portal DIL asks); xdg-open when
// that cannot be asked.
void shell_open(const PathStr& file, const PathStr& dir)
{
    if (dil::url::open_external(file_uri(file)))
        return;
    std::thread([file, dir] {
        const char* argv[] = { "xdg-open", file.c_str(), nullptr };
        posix_spawn_file_actions_t acts;
        posix_spawn_file_actions_init(&acts);
        if (!dir.empty())
            posix_spawn_file_actions_addchdir_np(&acts, dir.c_str());
        pid_t pid = 0;
        if (::posix_spawnp(&pid, "xdg-open", &acts, nullptr, const_cast<char* const*>(argv), environ) == 0) {
            int status = 0;
            ::waitpid(pid, &status, 0);
        }
        posix_spawn_file_actions_destroy(&acts);
    }).detach();
}

// (A shortcut file is Windows'; a link here is the file system's own, and is
// followed by it.)
PathStr link_target(const PathStr&) { return PathStr(); }

PathStr pick_folder(void*, const Char* title, const PathStr& dir)
{
    struct Wait
    {
        std::mutex              m;
        std::condition_variable cv;
        bool                    done = false;
        PathStr                 picked;
    };
    auto w = std::make_shared<Wait>();
    const std::string t = title ? title : "";
    dil::post([w, t, dir] {
        dil::platform::FolderRequest r;
        r.title     = t;
        r.start_dir = dir;
        const bool asked = dil::platform::can_pick_folder() &&
                           dil::platform::pick_folder(r, [w](const dil::platform::PickResult& res) {
                               std::lock_guard<std::mutex> g(w->m);
                               if (res.ok)
                                   w->picked = res.path;
                               w->done = true;
                               w->cv.notify_all();
                           });
        if (!asked) {
            std::lock_guard<std::mutex> g(w->m);
            w->done = true;
            w->cv.notify_all();
        }
    });
    std::unique_lock<std::mutex> lock(w->m);
    w->cv.wait(lock, [&] { return w->done; });
    return w->picked;
}

void set_text_render(int) {}

// ---- windows and keys ---------------------------------------------------------------

// (A window is known here by DIL's own: the desktop gives a program neither
// its windows' order nor where on the screen they are.)
void* native_window(const void* window) { return const_cast<void*>(window); }
int   last_used(const std::vector<void*>&) { return -1; }
bool  to_screen(void*, double, double, int&, int&) { return false; }

bool shift_down() { return (dil::input::held_modifiers() & dil::keys::ShiftModifier) != 0; }
bool ctrl_down() { return (dil::input::held_modifiers() & dil::keys::ControlModifier) != 0; }

} // namespace sys
} // namespace bridge

// ---- the files on the clipboard (src/ops.h) ------------------------------------------
//
// The desktop's own, as its file managers leave them there: "text/uri-list"
// (every one reads it), GNOME's "x-special/gnome-copied-files" (a first line
// "cut" or "copy", then the same list: how Files, Nemo, Caja and Thunar tell a
// cut) and KDE's "application/x-kde-cutselection" ("1": Dolphin's), with the
// paths as plain text for a paste into anything else. Through DIL's display
// (the Wayland data device, X11's selections): the frame thread's.
//
// The desktop tells a program nothing when the clipboard changes hands: what
// it offers is looked at every so often, and a change said then.

namespace ops {

namespace {

namespace lx = dil::desktop::lx;

const char* const kUris  = "text/uri-list";
const char* const kGnome = "x-special/gnome-copied-files";
const char* const kKde   = "application/x-kde-cutselection";

uint32_t        g_clip_serial = 1;
std::string     g_clip_seen;        // the kinds of data the clipboard offered when last looked at
uint32_t        g_clip_puts   = 0;
dil::TimerHandle g_clip_watch;

std::string uri_of(const PathStr& path)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string       out   = "file://";
    for (unsigned char c : path) {
        if (c == '/' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~')
            out += (char)c;
        else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

// "file:///a%20b" (or "file://host/a") as a path; "" for anything else.
PathStr path_of_uri(const std::string& uri)
{
    if (uri.compare(0, 7, "file://") != 0)
        return PathStr();
    auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    PathStr out;
    for (size_t i = 7; i < uri.size(); ++i) {
        if (uri[i] == '%' && i + 2 < uri.size() && digit(uri[i + 1]) >= 0 && digit(uri[i + 2]) >= 0) {
            out += (char)(digit(uri[i + 1]) * 16 + digit(uri[i + 2]));
            i += 2;
        } else
            out += uri[i];
    }
    const size_t slash = out.find('/');
    return slash == PathStr::npos ? PathStr() : out.substr(slash);
}

std::vector<std::string> lines_of(const std::string& body)
{
    std::vector<std::string> out;
    for (size_t at = 0; at < body.size();) {
        const size_t end  = std::min(body.find('\n', at), body.size());
        std::string  line = body.substr(at, end - at);
        at                = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == '\0'))
            line.pop_back();
        if (!line.empty())
            out.push_back(std::move(line));
    }
    return out;
}

bool has(const std::vector<std::string>& types, const char* type)
{
    for (const std::string& t : types)
        if (t == type)
            return true;
    return false;
}

// What the clipboard offers now, as one text: different once anything else is put there.
std::string offered()
{
    lx::Display* d = lx::current_display();
    std::string  out;
    if (d)
        for (const std::string& t : d->clipboard_types())
            out += t + "\n";
    return out;
}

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

// Looked at again: a change counted and said.
void clip_look()
{
    std::string now = offered();
    if (now == g_clip_seen)
        return;
    g_clip_seen.swap(now);
    ++g_clip_serial;
    clip_said();
}

} // namespace

// (bridge_os.h's listen_clipboard(): from here on the clipboard is watched.)
void clip_watch()
{
    g_clip_seen = offered();
    g_clip_watch.cancel();
    g_clip_watch = dil::every(700, [] { clip_look(); });
}

bool clip_set(const std::vector<PathStr>& paths, bool cut)
{
    lx::Display* d = lx::current_display();
    if (!d || paths.empty())
        return false;
    std::string uris, gnome = cut ? "cut" : "copy", plain;
    for (const PathStr& p : paths) {
        const std::string u = uri_of(p);
        uris += u + "\r\n";
        gnome += "\n" + u;
        plain += (plain.empty() ? "" : "\n") + p;
    }
    std::vector<std::pair<std::string, std::string>> items = { { kUris, uris }, { kGnome, gnome } };
    if (cut)
        items.push_back({ kKde, "1" });
    items.push_back({ "text/plain;charset=utf-8", plain });
    items.push_back({ "UTF8_STRING", plain });
    // (A kind of its own each time, so that two puts never offer the same kinds:
    // that is all there is to tell one clipboard from the next by.)
    items.push_back({ "application/x-filo-" + std::to_string(os::pid()) + "-" + std::to_string(++g_clip_puts), "1" });
    d->clipboard_put(items);
    clip_look();
    return true;
}

bool clip_get(std::vector<PathStr>& paths, bool& cut)
{
    paths.clear();
    cut            = false;
    lx::Display* d = lx::current_display();
    if (!d)
        return false;
    const std::vector<std::string> types = d->clipboard_types();
    std::string                    body;
    if (has(types, kGnome) && d->clipboard_read(kGnome, body)) {
        const std::vector<std::string> lines = lines_of(body);
        cut = !lines.empty() && lines[0] == "cut";
        for (size_t i = 1; i < lines.size(); ++i) {
            const PathStr p = path_of_uri(lines[i]);
            if (!p.empty())
                paths.push_back(p);
        }
        if (!paths.empty())
            return true;
    }
    body.clear();
    if (!has(types, kUris) || !d->clipboard_read(kUris, body))
        return false;
    for (const std::string& line : lines_of(body)) {
        const PathStr p = line[0] == '#' ? PathStr() : path_of_uri(line);
        if (!p.empty())
            paths.push_back(p);
    }
    std::string mark;
    cut = has(types, kKde) && d->clipboard_read(kKde, mark) && !mark.empty() && mark[0] == '1';
    return !paths.empty();
}

bool clip_has_files()
{
    lx::Display* d = lx::current_display();
    if (!d)
        return false;
    const std::vector<std::string> types = d->clipboard_types();
    return has(types, kUris) || has(types, kGnome);
}

// (Nothing takes a clipboard away here: an empty text is put in the files' place.)
void clip_clear()
{
    if (lx::Display* d = lx::current_display()) {
        d->set_clipboard_text(std::string());
        clip_look();
    }
}

uint32_t clip_serial()
{
    clip_look();
    return g_clip_serial;
}

void  set_clip_window(void*) {}
void* clip_window() { return nullptr; }

} // namespace ops
} // namespace fx

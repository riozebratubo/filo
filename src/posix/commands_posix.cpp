// What the user's commands (src/commands_os.h) ask of the system, on Linux
// and macOS: a program started with its parameters; a folder picked.
#include "src/commands_os.h"

#include "src/bridge_os.h"
#include "src/posix/os_posix.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_pick.h"

#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>

#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace fx {
namespace commands {
namespace sys {

namespace {

// A line of parameters as its arguments: parted at blanks, what is between
// double quotes kept whole (the quotes go), \" a quote, \\ before a quote a
// backslash -- as the line was written by src/commands.cpp's expand().
std::vector<std::string> arguments(const std::string& line)
{
    std::vector<std::string> out;
    std::string              cur;
    bool                     in_q = false, any = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\\') {
            size_t n = 0;
            while (i + n < line.size() && line[i + n] == '\\')
                ++n;
            if (i + n < line.size() && line[i + n] == '"') {
                cur.append(n / 2, '\\');
                if (n % 2) {
                    cur += '"';
                    i += n;
                } else
                    i += n - 1;
            } else {
                cur.append(n, '\\');
                i += n - 1;
            }
            any = true;
        } else if (c == '"') {
            in_q = !in_q;
            any  = true;
        } else if (!in_q && (c == ' ' || c == '\t')) {
            if (any)
                out.push_back(cur);
            cur.clear();
            any = false;
        } else {
            cur += c;
            any = true;
        }
    }
    if (any)
        out.push_back(cur);
    return out;
}

bool runs(const std::string& path)
{
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::access(path.c_str(), X_OK) == 0;
}

} // namespace

PathStr find_program(const PathStr& program)
{
    if (program.empty() || program.find('/') != PathStr::npos)
        return program;
    const PathStr path = os::env("PATH");
    size_t        at   = 0;
    while (at <= path.size()) {
        const size_t  end = std::min(path.find(':', at), path.size());
        const PathStr dir = path.substr(at, end - at);
        at                = end + 1;
        if (!dir.empty() && runs(dir + "/" + program))
            return dir + "/" + program;
    }
    return program;
}

size_t start_lines(const PathStr& program, const PathStr& dir, const std::vector<PathStr>& lines, std::string& why)
{
    const PathStr found = find_program(program);
    struct stat   st;
    if (found.find('/') == PathStr::npos || ::stat(found.c_str(), &st) != 0) {
        why = os::error_text(os::err::not_found);
        return lines.size();
    }
    // What is no program -- a document, a folder -- is opened as the desktop opens it.
    const bool as_document = !runs(found);
#ifdef __APPLE__
    // An application is a folder here ("TextEdit.app"): started by the
    // system's own `open`, which hands it the line's parameters; so is a
    // document or a plain folder, opened as the Finder opens it. (There is no
    // xdg-open on a Mac: every such command said "not found".)
    const size_t dot    = found.find_last_of('.');
    const bool   bundle = as_document && S_ISDIR(st.st_mode) && dot != PathStr::npos && found.find('/', dot) == PathStr::npos &&
                          strcasecmp(found.c_str() + dot, ".app") == 0;
#endif
    size_t     failed      = 0;
    for (const PathStr& line : lines) {
        std::vector<std::string> args = arguments(line);
        std::vector<const char*> argv;
#ifdef __APPLE__
        if (as_document) {
            argv.push_back("/usr/bin/open");
            if (bundle)
                argv.push_back("-a");
        }
        argv.push_back(found.c_str());
        // (Parameters that are all items on the disk are what the application
        // is to open, as dropped on it; anything else is its own to read.)
        bool files = bundle && !args.empty();
        for (const std::string& a : args) {
            struct stat item;
            files = files && !a.empty() && a[0] == '/' && ::stat(a.c_str(), &item) == 0;
        }
        if (bundle && !args.empty() && !files)
            argv.push_back("--args");
        if (!as_document || bundle)
            for (const std::string& a : args)
                argv.push_back(a.c_str());
#else
        if (as_document)
            argv.push_back("xdg-open");
        argv.push_back(found.c_str());
        if (!as_document)
            for (const std::string& a : args)
                argv.push_back(a.c_str());
#endif
        argv.push_back(nullptr);
        posix_spawn_file_actions_t acts;
        posix_spawn_file_actions_init(&acts);
        if (!dir.empty())
            posix_spawn_file_actions_addchdir_np(&acts, dir.c_str());
        pid_t     pid = 0;
        const int e   = os::spawn_program(&pid, argv[0], true, &acts, const_cast<char* const*>(argv.data()));
        posix_spawn_file_actions_destroy(&acts);
        if (e != 0) {
            ++failed;
            if (why.empty())
                why = os::error_text(os::error_of(e));
            continue;
        }
        os::reap(pid);   // (its end taken, whenever it comes)
    }
    return failed;
}

void* front_window() { return nullptr; }

namespace {

// A file, by the desktop's own dialog (DIL asks it: the portal on Linux, the
// system's panel on a Mac), opened in `dir`. Asked on the frame thread; the
// caller -- never that thread -- waits. Empty: none picked, or no dialog.
PathStr pick_file(const std::string& title, const PathStr& dir, const std::vector<dil::platform::FileFilter>& filters)
{
    struct Wait
    {
        std::mutex              m;
        std::condition_variable cv;
        bool                    done = false;
        PathStr                 picked;
    };
    auto w = std::make_shared<Wait>();
    dil::post([w, title, dir, filters] {
        dil::platform::OpenRequest r;
        r.title     = title;
        r.start_dir = dir;
        r.filters   = filters;
        const bool asked = dil::platform::can_open_file() &&
                           dil::platform::open_file(r, [w](const dil::platform::PickResult& res) {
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

// The folder a path typed so far is in, when there is one: where a dialog opens.
PathStr folder_of(const PathStr& typed)
{
    const size_t slash = typed.rfind('/');
    if (typed.empty() || typed[0] != '/' || slash == PathStr::npos)
        return PathStr();
    const PathStr dir = slash == 0 ? PathStr("/") : typed.substr(0, slash);
    struct stat st;
    return ::stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode) ? dir : PathStr();
}

#ifndef __APPLE__
// The family a font file holds, as fontconfig reads it (its own tool: the
// setting names a family, and the desktop has no dialog that lists them).
// Empty when it cannot say.
PathStr family_in(const PathStr& file)
{
    int fds[2];
    if (::pipe(fds) != 0)
        return PathStr();
    posix_spawn_file_actions_t acts;
    posix_spawn_file_actions_init(&acts);
    posix_spawn_file_actions_adddup2(&acts, fds[1], 1);
    posix_spawn_file_actions_addclose(&acts, fds[0]);
    posix_spawn_file_actions_addopen(&acts, 2, "/dev/null", O_WRONLY, 0);
    const char* const argv[] = { "fc-scan", "--format", "%{family[0]}", file.c_str(), nullptr };
    pid_t       pid = 0;
    const int   r   = ::posix_spawnp(&pid, "fc-scan", &acts, nullptr, const_cast<char* const*>(argv), environ);
    posix_spawn_file_actions_destroy(&acts);
    ::close(fds[1]);
    PathStr out;
    if (r == 0) {
        char    buf[256];
        ssize_t n;
        while ((n = ::read(fds[0], buf, sizeof buf)) > 0 && out.size() < 1024)
            out.append(buf, (size_t)n);
        int status = 0;
        ::waitpid(pid, &status, 0);
    }
    ::close(fds[0]);
    const size_t line = out.find('\n');
    return line == PathStr::npos ? out : out.substr(0, line);
}
#endif

} // namespace

// By the desktop's own dialog: a program (0: any file -- a script is one), a
// folder (1), a font (2). A font is picked as its file, among the system's,
// and what is kept is the family in it: the setting names a family. (On a Mac
// a font is typed: nothing there reads a family out of a file for Filo.)
bool pick(void* owner, int what, const PathStr& current, PathStr& out)
{
    if (what == 1) {
        out = bridge::sys::pick_folder(owner, "Folder", current);
        return !out.empty();
    }
    if (what == 0) {
        out = pick_file("Program", folder_of(current), {});
        return !out.empty();
    }
#ifdef __APPLE__
    return false;
#else
    const PathStr file = pick_file("Font", "/usr/share/fonts", { { "Fonts", { "*.ttf", "*.otf", "*.ttc", "*.otc" } } });
    if (file.empty())
        return false;
    out = family_in(file);
    return !out.empty();
#endif
}

} // namespace sys
} // namespace commands
} // namespace fx

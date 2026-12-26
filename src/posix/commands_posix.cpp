// What the user's commands (src/commands_os.h) ask of the system, on Linux
// and macOS: a program started with its parameters; a folder picked.
#include "src/commands_os.h"

#include "src/bridge_os.h"
#include "src/posix/os_posix.h"

#include <cerrno>
#include <cstring>
#include <thread>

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
    size_t     failed      = 0;
    for (const PathStr& line : lines) {
        std::vector<std::string> args = arguments(line);
        std::vector<const char*> argv;
        if (as_document)
            argv.push_back("xdg-open");
        argv.push_back(found.c_str());
        if (!as_document)
            for (const std::string& a : args)
                argv.push_back(a.c_str());
        argv.push_back(nullptr);
        posix_spawn_file_actions_t acts;
        posix_spawn_file_actions_init(&acts);
        if (!dir.empty())
            posix_spawn_file_actions_addchdir_np(&acts, dir.c_str());
        pid_t     pid = 0;
        const int e   = ::posix_spawnp(&pid, argv[0], &acts, nullptr, const_cast<char* const*>(argv.data()), environ);
        posix_spawn_file_actions_destroy(&acts);
        if (e != 0) {
            ++failed;
            if (why.empty())
                why = os::error_text(os::error_of(e));
            continue;
        }
        std::thread([pid] {   // (its end taken, whenever it comes)
            int status = 0;
            ::waitpid(pid, &status, 0);
        }).detach();
    }
    return failed;
}

void* front_window() { return nullptr; }

// A folder, by the desktop's own dialog. (A program and a font are typed:
// the desktop has no dialog that picks one.)
bool pick(void* owner, int what, const PathStr& current, PathStr& out)
{
    if (what != 1)
        return false;
    out = bridge::sys::pick_folder(owner, "Folder", current);
    return !out.empty();
}

} // namespace sys
} // namespace commands
} // namespace fx

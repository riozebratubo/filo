// What Linux keeps from a program of the user's -- see src/perms.h. Files are
// by their own permission bits, with no prompt to be had beforehand. A phone's
// or a camera's device node is the desktop's to give (a udev rule, as a rule
// there already): where one that is connected was not given, an administrator
// can hand it to this user, until it is unplugged.
#include "src/perms.h"

#include "src/mtp.h"
#include "src/posix/usb_pipe.h"

#include "dil/runtime/dil_log.h"

#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>

extern char** environ;

namespace fx {
namespace perms {
namespace sys {
namespace {

const char* const kUsb = "linux.usb";

// The device nodes of the phones and cameras connected ("usb:001/004":
// src/linux/usb_linux.cpp scan()).
std::vector<std::string> connected()
{
    std::vector<std::string>     out;
    std::vector<mtp::usb::Found> found;
    mtp::usb::list(found);
    for (const mtp::usb::Found& f : found)
        if (f.id.compare(0, 4, "usb:") == 0)
            out.push_back("/dev/bus/usb/" + f.id.substr(4));
    return out;
}

// ...and of those, the ones this user may not open. (Of a list already made:
// the devices were gone through twice each time the page looked.)
std::vector<std::string> closed_of(const std::vector<std::string>& all)
{
    std::vector<std::string> out;
    for (const std::string& node : all)
        if (::access(node.c_str(), R_OK | W_OK) != 0 && (errno == EACCES || errno == EPERM))
            out.push_back(node);
    return out;
}

// pkexec, in PATH.
bool can_prompt()
{
    const char*       path = ::getenv("PATH");
    const std::string all  = path && *path ? path : "/usr/bin:/bin";
    for (size_t at = 0; at <= all.size();) {
        const size_t end = std::min(all.find(':', at), all.size());
        if (end > at && ::access((all.substr(at, end - at) + "/pkexec").c_str(), X_OK) == 0)
            return true;
        at = end + 1;
    }
    return false;
}

} // namespace

std::vector<Item> items(const std::set<std::string>&)
{
    std::vector<Item> out;
    const bool        prompt = can_prompt();
    const std::vector<std::string> all = connected();
    out.push_back({ kUsb, "Phones and cameras",
                    "To open a phone or camera connected by USB. Your desktop usually gives this by itself; where it did not, an "
                    "administrator's password gives you the device until it is unplugged.",
                    all.empty() ? State::Absent : closed_of(all).empty() ? State::Allowed : State::Refused, false,
                    false });   // (Ask wants an administrator's password)
    out.push_back({ "linux.admin", "Administrator rights",
                    prompt ? "For what only an administrator may change. Never kept: the system asks for a password when you choose "
                             "\"Try as administrator\"."
                           : "For what only an administrator may change. This system has no way to ask for it: pkexec (polkit) was "
                             "not found. Install it to use \"Try as administrator\".",
                    prompt ? State::OnDemand : State::Absent });
    return out;
}

void ask(const std::string& id, bool)
{
    if (id != kUsb)
        return;
    std::vector<std::string> args = { "pkexec", "chown", std::to_string((unsigned long)::getuid()) };
    const std::vector<std::string> closed = closed_of(connected());
    if (closed.empty())
        return;
    args.insert(args.end(), closed.begin(), closed.end());
    std::vector<char*> argv;
    for (std::string& a : args)
        argv.push_back(&a[0]);
    argv.push_back(nullptr);
    pid_t     pid = 0;
    const int e   = ::posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), environ);
    if (e != 0) {
        dil::log_info("filo", "permissions: pkexec could not be started (%d)", e);
        return;
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        mtp::rescan();   // opened now
}

} // namespace sys
} // namespace perms
} // namespace fx

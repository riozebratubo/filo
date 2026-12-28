// What macOS keeps from a program until the user agrees -- see src/perms.h.
//
// The user's own folders, drives and shares: the system asks the first time a
// program opens one, and only then; refused once, it never asks again, and
// only System Settings changes it. There is no call that says how one stands,
// so one not asked for yet is not looked at (the look would ask).
//
// Full Disk Access: the system never asks for it; the user switches it on in
// System Settings, where a program is listed once it has tried to open
// something that needs it. It stands for all the others.
#include "src/perms.h"

#include "src/mac/mac.h"

#include "dil/runtime/dil_log.h"

#import <AppKit/AppKit.h>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>

namespace fx {
namespace perms {
namespace sys {
namespace {

const char* const kFull = "mac.full";

PathStr home() { return os::known_folder(os::Folder::Home); }

// Opened, never read: only a program with Full Disk Access may.
bool full_access()
{
    const PathStr at = home() + "/Library/Application Support/com.apple.TCC/TCC.db";
    const int     fd = ::open(at.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    ::close(fd);
    return true;
}

// Whether the system keeps the folder closed. The first time, this is what
// makes it ask, and it waits for the answer. (EPERM is that refusal; EACCES
// is the folder's own permission bits.)
bool closed_to_us(const PathStr& dir)
{
    errno  = 0;
    DIR* d = ::opendir(dir.c_str());
    if (!d)
        return errno == EPERM;
    errno            = 0;
    const bool closed = !::readdir(d) && errno == EPERM;
    ::closedir(d);
    return closed;
}

bool is_dir(const PathStr& p)
{
    struct stat st;
    return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

struct Place
{
    std::string          id, label, hint;
    std::vector<PathStr> paths;   // what is opened to ask; none: nothing to ask about now
};

std::vector<Place> places()
{
    std::vector<Place> out;
    const auto         folder = [&](const char* id, const char* label, os::Folder which) {
        const PathStr p = os::known_folder(which);
        out.push_back({ id, label, "To list your " + std::string(label) + " and work on what is in it.",
                        p.empty() ? std::vector<PathStr>() : std::vector<PathStr>{ p } });
    };
    folder("mac.desktop", "Desktop folder", os::Folder::Desktop);
    folder("mac.documents", "Documents folder", os::Folder::Documents);
    folder("mac.downloads", "Downloads folder", os::Folder::Downloads);

    Place drives{ "mac.removable", "Removable volumes", "USB sticks, cards and outside disks. The system asks only while one is connected.", {} };
    Place shares{ "mac.network", "Network volumes", "Shares of other computers. The system asks only while one is connected.", {} };
    for (const mac::Volume& v : mac::volumes()) {
        if (!v.browse || v.at.compare(0, 9, "/Volumes/") != 0)
            continue;
        if (!v.local)
            shares.paths.push_back(v.at);
        else if (mac::disk_facts(v.at).removable)
            drives.paths.push_back(v.at);
    }
    out.push_back(drives);
    out.push_back(shares);

    // The cloud folders: each provider is asked about by itself.
    const PathStr icloud = home() + "/Library/Mobile Documents/com~apple~CloudDocs";
    if (is_dir(icloud))
        out.push_back({ "mac.cloud:iCloud", "iCloud Drive", "To list iCloud Drive and work on what is in it.", { icloud } });
    const PathStr cloud = home() + "/Library/CloudStorage";
    if (DIR* d = ::opendir(cloud.c_str())) {
        std::vector<std::string> names;
        while (const dirent* e = ::readdir(d))
            if (e->d_name[0] != '.' && !strchr(e->d_name, '|'))
                names.push_back(e->d_name);
        ::closedir(d);
        std::sort(names.begin(), names.end());
        for (const std::string& n : names)
            out.push_back({ "mac.cloud:" + n, n, "A cloud folder: to list it and work on what is in it.", { cloud + "/" + n } });
    }
    return out;
}

void open_settings(const char* pane)
{
    const std::string url = std::string("x-apple.systempreferences:com.apple.preference.security?") + pane;
    dispatch_async(dispatch_get_main_queue(), ^{
        @autoreleasepool {
            NSURL* at = [NSURL URLWithString:[NSString stringWithUTF8String:url.c_str()]];
            if (![NSWorkspace.sharedWorkspace openURL:at])
                dil::log_info("filo", "permissions: System Settings did not open (%s)", url.c_str());
        }
    });
}

} // namespace

std::vector<Item> items(const std::set<std::string>& asked)
{
    std::vector<Item> out;
    const bool        full = full_access();
    out.push_back({ kFull, "Full Disk Access",
                    "Everything below at once, and what else the system keeps closed: the whole Trash, Mail, Safari, other programs' "
                    "data. The system does not ask for this one: Ask opens System Settings, where you switch Filo on. It may only "
                    "count once Filo is started again.",
                    full ? State::Allowed : State::Refused, true, false });   // (Ask opens System Settings)
    for (const Place& p : places()) {
        Item it{ p.id, p.label, p.hint, State::Unknown };
        if (full)
            it.state = State::Allowed;
        else if (p.paths.empty())
            it.state = State::Absent;
        else if (asked.count(p.id))
            it.state = std::any_of(p.paths.begin(), p.paths.end(), closed_to_us) ? State::Refused : State::Allowed;
        out.push_back(it);
    }
    out.push_back({ "mac.admin", "Administrator rights",
                    "For what only an administrator may change. Never kept: the system asks for a name and password when you choose "
                    "\"Try as administrator\".",
                    State::OnDemand });
    return out;
}

void ask(const std::string& id, bool alone)
{
    if (id == kFull) {
        if (!full_access())   // (the try puts Filo in the list there)
            open_settings("Privacy_AllFiles");
        return;
    }
    for (const Place& p : places()) {
        if (p.id != id)
            continue;
        const auto from   = std::chrono::steady_clock::now();
        bool       closed = false;
        for (const PathStr& dir : p.paths)
            closed = closed_to_us(dir) || closed;
        // Closed at once: refused some time before, and the system did not ask.
        // Nobody answers a question this fast.
        if (closed && alone && std::chrono::steady_clock::now() - from < std::chrono::milliseconds(400))
            open_settings("Privacy_FilesAndFolders");
        return;
    }
}

} // namespace sys
} // namespace perms
} // namespace fx

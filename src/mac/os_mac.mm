// The small OS helper's Mac half -- see src/os.h and src/posix/os_posix.cpp,
// which has everything Linux and macOS answer alike. Here: what macOS says
// through Cocoa or its own kernel calls -- what this system has, the user's
// folders, a date as the user's settings write one, and the About page's lines.
#include "src/posix/os_posix.h"

#include "src/listing.h"

#import <Foundation/Foundation.h>

#include <mach/mach.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <mutex>

namespace fx {
namespace os {

// ---- what this system has -------------------------------------------------------

const Caps& caps()
{
    static const Caps c = [] {
        Caps w;
        w.permissions    = true;
        w.trash          = true;    // src/mac/bin_mac.mm
        w.trashPerVolume = true;
        w.openWith       = true;    // src/mac/apps_mac.mm
        w.dilDrops       = true;    // src/posix/dnd_posix.cpp
        w.devices        = true;    // src/posix/mtp_usb.cpp over src/mac/usb_mac.cpp
        w.devicesTaken   = true;
        // The usual volume finds "A" for "a" (and keeps the case it was made
        // with); one formatted otherwise says so itself (src/mac/mac.h folds_names).
        w.caseSensitive  = false;
        w.systemItems    = true;    // src/posix/os_posix.cpp: .DS_Store and the like
        return w;
    }();
    return c;
}

// (src/os.h Words. "Locations" is src/mac/places_mac.cpp's heading().)
const Words& words()
{
    static const Words w = [] {
        Words t;
        t.bin      = "Trash";
        t.system   = "macOS";
        t.systems  = "macOS's";
        t.files    = "the Finder";
        t.computer = "Locations";
        t.drive    = "volume";
        t.drives   = "volumes";
        t.bar      = "Dock icon";
        t.barHint  = "Filo's icon in the Dock shows how far the operations are: a bar in the accent colour as they go, yellow while one is paused "
                     "or asks about a name, red when one failed (until it is dismissed).";
        t.wheel    = "a row for each line the system counts, at the scrolling speed of its Mouse settings, as the Finder does";
        t.kept     = "In your Library's Application Support folder.";
        t.upElse   = "";   // (nowhere: "/" has nothing above it)
        t.trashRow = " The Trash is this section's last row, and goes with it.";
        t.binNames = "gets the files where the Trash keeps them";
        t.ownIcons = "application, and each .icns, .webloc and .inetloc file,";
        t.hidden   = "Files and folders whose name starts with a dot";
        t.network  = "Shares and other network volumes";
        t.devicesTaken = " While Filo has a device no other program does (Android File Transfer, Image Capture). One "
                         "another program keeps is shown with that said, and asked for only after you say yes. Off: Filo "
                         "leaves phones and cameras alone.";
        return t;
    }();
    return w;
}

// (src/os.h Fonts. A family is found by CoreText; one that is not installed
// leaves the system's own.)
const Fonts& fonts()
{
    static const Fonts f = { "macOS's own (San Francisco)|Helvetica Neue|Helvetica|Arial|Avenir Next|Verdana|Georgia|Menlo|Monaco",
                             { "", "Helvetica Neue", "Helvetica", "Arial", "Avenir Next", "Verdana", "Georgia", "Menlo", "Monaco" },
                             "the family's name as Font Book lists it (\"Optima\", \"Gill Sans\")" };
    return f;
}

// ---- the user's folders -----------------------------------------------------------

namespace {

PathStr home_dir()
{
    const char* h = ::getenv("HOME");
    if (h && *h == '/')
        return h;
    struct passwd  pw;
    struct passwd* found = nullptr;
    char           buf[4096];
    if (::getpwuid_r(::getuid(), &pw, buf, sizeof buf, &found) == 0 && found && found->pw_dir)
        return found->pw_dir;
    return "/";
}

PathStr search_path(NSSearchPathDirectory which)
{
    @autoreleasepool {
        NSArray<NSString*>* found = NSSearchPathForDirectoriesInDomains(which, NSUserDomainMask, YES);
        NSString*           first = found.firstObject;
        return first ? PathStr(first.fileSystemRepresentation) : PathStr();
    }
}

} // namespace

// (No portable Filo: beside the program is inside the bundle.)
PathStr portable_folder(const PathStr&) { return PathStr(); }
PathStr settings_leaf(const PathStr&) { return "Filo"; }   // ~/Library/Application Support/Filo

PathStr known_folder(Folder which, Known how)
{
    PathStr out;
    switch (which) {
    case Folder::Desktop: out = search_path(NSDesktopDirectory); break;
    case Folder::Documents: out = search_path(NSDocumentDirectory); break;
    case Folder::Downloads: out = search_path(NSDownloadsDirectory); break;
    case Folder::Pictures: out = search_path(NSPicturesDirectory); break;
    case Folder::Music: out = search_path(NSMusicDirectory); break;
    case Folder::Videos: out = search_path(NSMoviesDirectory); break;
    case Folder::Home: out = home_dir(); break;
    case Folder::Settings: out = search_path(NSApplicationSupportDirectory); break;   // ~/Library/Application Support
    }
    if (how == Known::Made && !out.empty())
        make_folders(out);
    else if (how == Known::Checked && !out.empty()) {
        // (Asked what it is, not what is in it: no permission is asked for.)
        struct stat st;
        if (::stat(out.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
            out.clear();
    }
    return out;
}

// (The screens' work areas: src/posix/windows_posix.cpp.)

// ---- time -------------------------------------------------------------------------

// By the user's own settings for dates and times (System Settings > General >
// Language & Region): a program started from the Dock has none of them in its
// environment, so the C library's locale says nothing here.
bool short_date_time(const DateTime& local, std::string& out)
{
    static std::mutex       m;
    static NSDateFormatter* date = nil;
    static NSDateFormatter* time = nil;
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(m);
        if (!date) {
            // (The fields are the local moment already: written as if they were UTC's.)
            date          = [[NSDateFormatter alloc] init];
            date.timeZone = [NSTimeZone timeZoneForSecondsFromGMT:0];
            [date setLocalizedDateFormatFromTemplate:@"yMd"];
            time          = [[NSDateFormatter alloc] init];
            time.timeZone = [NSTimeZone timeZoneForSecondsFromGMT:0];
            [time setLocalizedDateFormatFromTemplate:@"jm"];   // hours as the user has them (12 or 24), minutes
        }
        struct tm t{};
        t.tm_year = local.year - 1900, t.tm_mon = local.month - 1, t.tm_mday = local.day;
        t.tm_hour = local.hour, t.tm_min = local.minute, t.tm_sec = local.second;
        const time_t s = ::timegm(&t);
        if (s == (time_t)-1)
            return false;
        NSDate*   when = [NSDate dateWithTimeIntervalSince1970:(NSTimeInterval)s];
        NSString* d    = [date stringFromDate:when];
        NSString* h    = [time stringFromDate:when];
        if (!d.length || !h.length)
            return false;
        // (The narrow space the system puts before "PM" is no letter every font has.)
        h   = [h stringByReplacingOccurrencesOfString:@"\u202f" withString:@" "];
        out = std::string(d.UTF8String) + " " + h.UTF8String;
        return true;
    }
}

// ---- for the About page -----------------------------------------------------------

std::string system_text()
{
    @autoreleasepool {
        const NSOperatingSystemVersion v = NSProcessInfo.processInfo.operatingSystemVersion;
        std::string name = "macOS " + std::to_string((long)v.majorVersion) + "." + std::to_string((long)v.minorVersion);
        if (v.patchVersion)
            name += "." + std::to_string((long)v.patchVersion);
        char   build[64] = {};
        size_t len       = sizeof build - 1;
        if (::sysctlbyname("kern.osversion", build, &len, nullptr, 0) == 0 && build[0])
            name += std::string(" (") + build + ")";
        struct utsname u{};
        if (::uname(&u) == 0)
            name += std::string(", ") + u.machine;
        return name;
    }
}

// What the system counts against this process (its "memory" in Activity
// Monitor), and what of it is in memory now.
bool memory_use(uint64_t& priv, uint64_t& resident)
{
    task_vm_info_data_t    info;
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (::task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) != KERN_SUCCESS)
        return false;
    priv     = (uint64_t)info.phys_footprint;
    resident = (uint64_t)info.resident_size;
    return true;
}

} // namespace os
} // namespace fx

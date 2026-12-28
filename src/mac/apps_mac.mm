// "Open with" on macOS (src/openwith.h): the applications the system says can
// open an item (Launch Services, through NSWorkspace), the one it opens it
// with first, and that choice changed. An application is named here by its
// bundle's path ("/Applications/Preview.app"); a kind of file by its uniform
// type ("public.png").
#include "src/openwith.h"

#include "dil/runtime/dil_log.h"

#import <AppKit/AppKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <sys/stat.h>

#include <algorithm>
#include <condition_variable>
#include <mutex>

namespace fx {
namespace openwith {

namespace {

const size_t kMost = 24;

NSURL* url_of(const PathStr& path, bool folder)
{
    NSString* s = [NSString stringWithUTF8String:path.c_str()];
    return s ? [NSURL fileURLWithPath:s isDirectory:folder] : nil;
}

// An application as the Finder names it ("Preview", in the user's language).
std::string name_of(NSURL* app)
{
    NSString* name = [NSFileManager.defaultManager displayNameAtPath:app.path];
    if ([name.pathExtension.lowercaseString isEqualToString:@"app"])
        name = name.stringByDeletingPathExtension;
    return name.length ? std::string(name.UTF8String) : std::string();
}

void add(std::vector<App>& out, NSURL* app)
{
    if (!app.fileSystemRepresentation)
        return;
    const std::string id = app.fileSystemRepresentation;
    for (const App& a : out)
        if (a.id == id)
            return;
    const std::string name = name_of(app);
    if (!name.empty())
        out.push_back({ id, name });
}

// The item's uniform type: by what the system knows of the item itself, else
// by its name's extension.
UTType* type_of(const PathStr& path, bool folder)
{
    NSURL* url = url_of(path, folder);
    if (!url)
        return nil;
    UTType* type = nil;
    if ([url getResourceValue:&type forKey:NSURLContentTypeKey error:nil] && type)
        return type;
    NSString* ext = url.pathExtension;
    return ext.length ? [UTType typeWithFilenameExtension:ext] : (folder ? UTTypeFolder : UTTypeData);
}

} // namespace

void apps_for(const PathStr& path, bool folder, std::vector<App>& out)
{
    out.clear();
    @autoreleasepool {
        NSURL* url = url_of(path, folder);
        if (!url)
            return;
        NSWorkspace* ws = NSWorkspace.sharedWorkspace;
        // The one the system opens it with first, then the others it names.
        if (NSURL* first = [ws URLForApplicationToOpenURL:url])
            add(out, first);
        for (NSURL* app in [ws URLsForApplicationsToOpenURL:url]) {
            if (out.size() >= kMost)
                break;
            add(out, app);
        }
    }
}

bool start(const std::string& id, const std::vector<PathStr>& paths, std::string& why)
{
    @autoreleasepool {
        NSString* at = [NSString stringWithUTF8String:id.c_str()];
        NSURL*    app = at ? [NSURL fileURLWithPath:at isDirectory:YES] : nil;
        struct stat st;
        if (!app || ::stat(id.c_str(), &st) != 0) {
            why = "the application is not there any more";
            return false;
        }
        NSMutableArray<NSURL*>* urls = [NSMutableArray array];
        for (const PathStr& p : paths) {
            const bool dir = ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
            if (NSURL* u = url_of(p, dir))
                [urls addObject:u];
        }
        if (urls.count == 0) {
            why = "nothing to open";
            return false;
        }
        // The system starts it and answers later: waited for a moment, so that
        // one that cannot start at all says so here.
        struct Wait
        {
            std::mutex              m;
            std::condition_variable cv;
            bool                    done = false, ok = false;
            std::string             said;
        };
        auto w = std::make_shared<Wait>();
        dispatch_async(dispatch_get_main_queue(), ^{
            [NSWorkspace.sharedWorkspace openURLs:urls
                             withApplicationAtURL:app
                                    configuration:[NSWorkspaceOpenConfiguration configuration]
                                completionHandler:^(NSRunningApplication*, NSError* error) {
                                    std::lock_guard<std::mutex> g(w->m);
                                    w->ok   = error == nil;
                                    w->said = error ? std::string(error.localizedDescription.UTF8String) : std::string();
                                    w->done = true;
                                    w->cv.notify_all();
                                }];
        });
        if (NSThread.isMainThread)
            return true;   // (its answer cannot come while this thread waits: what goes wrong is in the log)
        std::unique_lock<std::mutex> lock(w->m);
        if (!w->cv.wait_for(lock, std::chrono::seconds(5), [&] { return w->done; }))
            return true;   // still starting
        if (!w->ok)
            why = w->said.empty() ? std::string("it could not be started") : w->said;
        return w->ok;
    }
}

// (The system hands an application every item in one go.)
bool one_each(const std::string&) { return false; }

// Every application in the folders the system keeps them in, by name.
void all_apps(std::vector<App>& out)
{
    out.clear();
    @autoreleasepool {
        NSFileManager*      fm   = NSFileManager.defaultManager;
        NSMutableArray<NSURL*>* dirs = [NSMutableArray array];
        for (NSURL* d in [fm URLsForDirectory:NSApplicationDirectory inDomains:NSUserDomainMask | NSLocalDomainMask | NSSystemDomainMask])
            [dirs addObject:d];
        [dirs addObject:[NSURL fileURLWithPath:@"/System/Applications" isDirectory:YES]];
        [dirs addObject:[NSURL fileURLWithPath:@"/System/Library/CoreServices/Applications" isDirectory:YES]];
        for (NSURL* dir in dirs) {
            // (One folder down too: Utilities, a suite's own folder.)
            NSMutableArray<NSURL*>* look = [NSMutableArray arrayWithObject:dir];
            for (NSUInteger i = 0; i < look.count; ++i) {
                NSArray<NSURL*>* items = [fm contentsOfDirectoryAtURL:look[i]
                                           includingPropertiesForKeys:@[ NSURLIsDirectoryKey ]
                                                              options:NSDirectoryEnumerationSkipsHiddenFiles
                                                                error:nil];
                for (NSURL* item in items) {
                    if ([item.pathExtension.lowercaseString isEqualToString:@"app"])
                        add(out, item);
                    else if (i == 0) {
                        NSNumber* is_dir = nil;
                        if ([item getResourceValue:&is_dir forKey:NSURLIsDirectoryKey error:nil] && is_dir.boolValue)
                            [look addObject:item];
                    }
                }
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const App& a, const App& b) {
        const int c = strcasecmp(a.name.c_str(), b.name.c_str());
        return c != 0 ? c < 0 : a.id < b.id;
    });
}

std::string kind_of(const PathStr& path, bool folder)
{
    @autoreleasepool {
        UTType* type = type_of(path, folder);
        // (A type the system made up for a name it does not know is no kind to set a program for.)
        return type && !type.dynamic && type.identifier ? std::string(type.identifier.UTF8String) : std::string();
    }
}

std::string kind_name(const std::string& kind)
{
    @autoreleasepool {
        NSString* id   = [NSString stringWithUTF8String:kind.c_str()];
        UTType*   type = id.length ? [UTType typeWithIdentifier:id] : nil;
        NSString* said = type.localizedDescription;
        if (!said.length)
            return std::string();
        NSString* first = [[said substringToIndex:1] localizedUppercaseString];
        return std::string([[first stringByAppendingString:[said substringFromIndex:1]] UTF8String]);
    }
}

// The system's own setting: every program that asks opens the kind with it
// from then on. (The system may ask the user to confirm the change.)
bool set_default(const std::string& kind, const std::string& id, std::string& why)
{
    @autoreleasepool {
        NSString* kid  = [NSString stringWithUTF8String:kind.c_str()];
        NSString* at   = [NSString stringWithUTF8String:id.c_str()];
        UTType*   type = kid.length ? [UTType typeWithIdentifier:kid] : nil;
        if (!type || !at.length) {
            why = "this kind of file has no name the system knows it by";
            return false;
        }
        NSURL* app = [NSURL fileURLWithPath:at isDirectory:YES];
        struct Wait
        {
            std::mutex              m;
            std::condition_variable cv;
            bool                    done = false, ok = false;
            std::string             said;
        };
        auto w = std::make_shared<Wait>();
        dispatch_async(dispatch_get_main_queue(), ^{
            [NSWorkspace.sharedWorkspace setDefaultApplicationAtURL:app
                                                  toOpenContentType:type
                                                  completionHandler:^(NSError* error) {
                                                      std::lock_guard<std::mutex> g(w->m);
                                                      w->ok   = error == nil;
                                                      w->said = error ? std::string(error.localizedDescription.UTF8String) : std::string();
                                                      w->done = true;
                                                      w->cv.notify_all();
                                                      if (error)
                                                          dil::log_info("filo", "open with: default not set: %s", w->said.c_str());
                                                  }];
        });
        if (NSThread.isMainThread)
            return true;   // (answered later: what goes wrong is in the log)
        std::unique_lock<std::mutex> lock(w->m);
        if (!w->cv.wait_for(lock, std::chrono::seconds(30), [&] { return w->done; }))
            return true;
        if (!w->ok)
            why = w->said.empty() ? std::string("the system did not take it") : w->said;
        return w->ok;
    }
}

} // namespace openwith
} // namespace fx

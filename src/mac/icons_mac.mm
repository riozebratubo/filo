// The system's own icons and thumbnails on macOS (src/icons.h), as pictures an
// Image names: "image://fxicon/<n>". A kind of file has one icon, asked of the
// workspace by its uniform type (the file is never touched); an item with a
// look of its own -- an application or another package, a pinned folder, a
// volume -- is asked by its path when its row comes into view. The Icons view's
// picture is the one Quick Look makes (a picture, a video's frame, a
// document's first page), or the item's icon where it makes none. All on DIL's
// picture worker.
#include "src/icons.h"
#include "src/appicons.h"

#include "src/mac/mac.h"
#include "src/posix/devthumb_posix.h"

#include "dil/runtime/dil.h"

#import <AppKit/AppKit.h>
#import <QuickLookThumbnailing/QuickLookThumbnailing.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace fx {

namespace mac {

// Whether a folder named with this extension (".app", lower case or not) is
// one the system shows as a single item: asked of the system once an extension.
bool package_ext(const char* ext, int len)
{
    if (len < 2 || len > 64 || ext[0] != '.')
        return false;
    std::string key(ext + 1, (size_t)len - 1);
    for (char& c : key)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    static std::mutex                            m;
    static std::unordered_map<std::string, bool> known;
    {
        std::lock_guard<std::mutex> g(m);
        const auto                  it = known.find(key);
        if (it != known.end())
            return it->second;
    }
    bool package = false;
    @autoreleasepool {
        NSString* e = [NSString stringWithUTF8String:key.c_str()];
        if (e.length) {
            UTType* type = [UTType typeWithFilenameExtension:e conformingToType:UTTypeDirectory];
            package      = type && !type.dynamic && [type conformsToType:UTTypePackage];
        }
    }
    std::lock_guard<std::mutex> g(m);
    known[key] = package;
    return package;
}

} // namespace mac

namespace icons {

namespace {

// A picture's source is a number; what it stands for is kept here. The first
// letter says what: 't' a kind of file by its extension ("t.png", "t/" a
// folder), 'i' an item by its path, 'h' an item's thumbnail, 'H' its icon at
// the thumbnail's size.
struct Key
{
    std::string key;
    uint64_t    used = 0;
};
std::mutex                           g_lock;
std::unordered_map<int, Key>         g_keys;
std::unordered_map<std::string, int> g_ids;
int                                  g_next_id = 1;
uint64_t                             g_tick    = 0;
size_t                               g_items   = 0;
const size_t                         kMostItems = 40000;

// Under the lock.
void trim()
{
    if (g_items <= kMostItems)
        return;
    std::vector<std::pair<uint64_t, int>> by_use;
    by_use.reserve(g_items);
    for (const auto& it : g_keys)
        if (it.second.key[0] != 't')
            by_use.push_back({ it.second.used, it.first });
    const size_t drop = by_use.size() / 4;
    std::nth_element(by_use.begin(), by_use.begin() + (ptrdiff_t)drop, by_use.end());
    for (size_t i = 0; i < drop; ++i) {
        const auto it = g_keys.find(by_use[i].second);
        g_ids.erase(it->second.key);
        g_keys.erase(it);
        --g_items;
    }
}

std::string source_of(const std::string& key)
{
    std::lock_guard<std::mutex> lock(g_lock);
    const auto                  it = g_ids.find(key);
    int                         id = 0;
    if (it != g_ids.end()) {
        id              = it->second;
        g_keys[id].used = ++g_tick;
    } else {
        id = g_next_id++;
        g_keys.emplace(id, Key{ key, ++g_tick });
        g_ids.emplace(key, id);
        if (key[0] != 't') {
            ++g_items;
            trim();
        }
    }
    return "image://fxicon/" + std::to_string(id);
}

std::string lower(const char* s, int len)
{
    std::string out(s, (size_t)len);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return out;
}

// `image` drawn into `width` x `height` pixels at most (its own shape kept),
// as straight RGBA.
bool pixels_of(CGImageRef image, int want, std::vector<uint8_t>& rgba, int& width, int& height)
{
    if (!image)
        return false;
    const size_t iw = CGImageGetWidth(image), ih = CGImageGetHeight(image);
    if (iw == 0 || ih == 0)
        return false;
    const double scale = std::min(1.0, std::min((double)want / (double)iw, (double)want / (double)ih));
    width              = std::max(1, (int)((double)iw * scale + 0.5));
    height             = std::max(1, (int)((double)ih * scale + 0.5));
    rgba.assign((size_t)width * (size_t)height * 4, 0);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef    ctx   = CGBitmapContextCreate(rgba.data(), (size_t)width, (size_t)height, 8, (size_t)width * 4, space,
                                                  (CGBitmapInfo)kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(space);
    if (!ctx)
        return false;
    CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
    CGContextDrawImage(ctx, CGRectMake(0, 0, width, height), image);
    CGContextRelease(ctx);
    // (Drawn with its colours already multiplied by how solid each dot is: divided back.)
    uint8_t* p = rgba.data();
    for (size_t i = 0, n = (size_t)width * (size_t)height; i < n; ++i, p += 4) {
        const unsigned a = p[3];
        if (a != 0 && a != 255) {
            p[0] = (uint8_t)std::min(255u, (p[0] * 255u + a / 2) / a);
            p[1] = (uint8_t)std::min(255u, (p[1] * 255u + a / 2) / a);
            p[2] = (uint8_t)std::min(255u, (p[2] * 255u + a / 2) / a);
        }
    }
    return true;
}

// An icon at `want` pixels: the drawing of it the system has nearest that size.
bool icon_pixels(NSImage* icon, int want, std::vector<uint8_t>& rgba, int& width, int& height)
{
    if (!icon)
        return false;
    NSRect     box   = NSMakeRect(0, 0, want, want);
    CGImageRef image = [icon CGImageForProposedRect:&box context:nil hints:nil];
    return pixels_of(image, want, rgba, width, height);
}

// Quick Look's picture of the file, waited for (its makers run in processes
// of their own; one that hangs is given up on).
bool thumb_pixels(const std::string& path, int want, std::vector<uint8_t>& rgba, int& width, int& height)
{
    NSString* s = [NSString stringWithUTF8String:path.c_str()];
    if (!s)
        return false;
    QLThumbnailGenerationRequest* ask =
        [[QLThumbnailGenerationRequest alloc] initWithFileAtURL:[NSURL fileURLWithPath:s]
                                                           size:CGSizeMake(want, want)
                                                          scale:1.0
                                            representationTypes:QLThumbnailGenerationRequestRepresentationTypeThumbnail];
    ask.iconMode = NO;
    dispatch_semaphore_t done  = dispatch_semaphore_create(0);
    __block CGImageRef   image = nullptr;
    [QLThumbnailGenerator.sharedGenerator generateBestRepresentationForRequest:ask
                                                             completionHandler:^(QLThumbnailRepresentation* made, NSError*) {
                                                                 if (made.CGImage)
                                                                     image = CGImageRetain(made.CGImage);
                                                                 dispatch_semaphore_signal(done);
                                                             }];
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(10 * NSEC_PER_SEC))) != 0) {
        [QLThumbnailGenerator.sharedGenerator cancelRequest:ask];
        return false;
    }
    const bool ok = pixels_of(image, want, rgba, width, height);
    if (image)
        CGImageRelease(image);
    return ok;
}

bool provide(const char* id, int want_w, int want_h, std::vector<uint8_t>& rgba, int& width, int& height)
{
    std::string key;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        const auto                  it = g_keys.find(atoi(id));
        if (it == g_keys.end())
            return false;
        it->second.used = ++g_tick;
        key             = it->second.key;
    }
    int want = want_w > want_h ? want_w : want_h;
    @autoreleasepool {
        // After a unit separator, what the item was when its row was made: not
        // its path. (The last one: a name may hold that character too.)
        if (key[0] == 'h' || key[0] == 'H' || key[0] == 'i') {
            const size_t stamp = key.rfind('\x1f');
            if (stamp != std::string::npos)
                key.erase(stamp);
        }
        // Another system's program (an AppImage, an APK, a Linux program with a
        // launcher beside it): its own picture, read out of the file -- the
        // system has none for it (src/appicons.h). Told by its name first, so
        // no other item pays for the asking; and one that turns out to have no
        // picture is given its kind's, as a row had before these were looked
        // into -- not asked of the workspace item by item.
        if ((key[0] == 'h' || key[0] == 'H' || key[0] == 'i') && fx::appicons::named(key.substr(1)) &&
            !fx::mtp::is_mtp(key.substr(1))) {
            const std::string path   = key.substr(1);
            bool              a_file = false;
            if (fx::appicons::pixels(path, want, rgba, width, height, nullptr, &a_file))
                return true;
            if (a_file && key[0] == 'i') {
                const size_t dot = path.find_last_of('.');
                const bool   ext = dot != std::string::npos && path.find('/', dot) == std::string::npos;
                key              = ext ? "t" + lower(path.c_str() + dot, (int)(path.size() - dot)) : std::string("t");
            }
        }
        // The Icons view's picture: the item's thumbnail, or its icon at that size.
        if (key[0] == 'h' || key[0] == 'H') {
            if (want <= 0)
                want = 96;
            // A phone's or camera's item: the picture the device keeps of
            // it, else its kind's icon (it is no file Quick Look could read).
            const bool device = fx::mtp::is_mtp(key.substr(1));
            if (device && key[0] == 'h' && fx::devthumb::pixels(key.substr(1), rgba, width, height))
                return true;
            if (!device && key[0] == 'h' && thumb_pixels(key.substr(1), want, rgba, width, height))
                return true;
            if (device)
                key = fx::devthumb::kind_key(key.substr(1));
            else
                key[0] = 'i';
        }
        if (want <= 0)
            want = 16;
        NSWorkspace* ws   = NSWorkspace.sharedWorkspace;
        NSImage*     icon = nil;
        if (key == "t/")
            icon = [ws iconForContentType:UTTypeFolder];
        else if (key[0] == 't') {
            // (".png" -- and a name with no extension, or one the system has
            // never heard of, as any file.)
            NSString* ext  = key.size() > 2 ? [NSString stringWithUTF8String:key.c_str() + 2] : nil;
            UTType*   type = ext.length ? [UTType typeWithFilenameExtension:ext] : nil;
            icon           = [ws iconForContentType:type ? type : UTTypeData];
        } else if (fx::mtp::is_mtp(key.substr(1))) {
            // A device, a storage or a folder on one (Pinned, Recent): a folder's.
            icon = [ws iconForContentType:UTTypeFolder];
        } else {
            NSString* path = [NSString stringWithUTF8String:key.c_str() + 1];
            icon           = path ? [ws iconForFile:path] : nil;
        }
        return icon_pixels(icon, want, rgba, width, height);
    }
}

} // namespace

void start() { dil::add_image_sized_provider("fxicon", &provide); }

std::string for_type(const Char* ext, int len, bool folder)
{
    return source_of(folder ? std::string("t/") : "t" + lower(ext, len));
}

std::string for_item(const PathStr& path, uint64_t stamp)
{
    return source_of("i" + path + '\x1f' + std::to_string(stamp));
}

std::string for_thumb(const PathStr& path, bool thumbnail, uint64_t stamp)
{
    return source_of((thumbnail ? "h" : "H") + path + '\x1f' + std::to_string(stamp));
}

// A file that carries its own picture (an icon file is its own).
bool own_icon(const Char* ext, int len)
{
    const std::string e = lower(ext, len);
    return e == ".icns" || e == ".webloc" || e == ".inetloc" || fx::appicons::by_ext(ext, len);
}

// A folder the system shows as one item -- an application, a bundle -- has the
// look of what it is (src/os.h kAttrPackage, set where the folder is read).
bool own_folder_icon(uint32_t attrs) { return (attrs & os::kAttrPackage) != 0; }

} // namespace icons
} // namespace fx

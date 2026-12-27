// A phone's or camera's item in the Icons view, on Linux and macOS: the small
// picture the device keeps of a photo or a video (src/mtp.h thumbnail(): a
// JPEG, decoded by DIL), and for the rest the key of its kind's icon as
// src/linux/icons_linux.cpp and src/mac/icons_mac.mm both write one -- "t/" a
// folder, "t.jpg" a file by its extension, "t" one with none. (What
// src/win/icons.cpp does for a device's item, through WIC.)
#pragma once

#include "src/mtp.h"

#include "dil/runtime/dil.h"

#include <string>
#include <vector>

namespace fx {
namespace devthumb {

// The item's extension, small letters, with its dot; "" for none.
inline std::string ext_of(const PathStr& path)
{
    const size_t dot = path.find_last_of('.');
    if (dot == PathStr::npos || path.find('/', dot) != PathStr::npos)
        return std::string();
    std::string e = path.substr(dot);
    for (char& c : e)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return e;
}

// Whether a device's file may have a thumbnail of its own (asking for one of
// a text file is a round trip to the device for nothing).
inline bool media_name(const PathStr& path)
{
    static const char* const kinds[] = { ".jpg", ".jpeg", ".png", ".gif", ".webp", ".heic", ".heif", ".avif", ".bmp", ".tif",
                                         ".tiff", ".dng", ".cr2", ".cr3", ".crw", ".nef", ".nrw", ".arw", ".srf", ".sr2",
                                         ".orf", ".raf", ".rw2", ".rwl", ".pef", ".srw", ".x3f", ".3fr", ".iiq", ".mp4",
                                         ".mov", ".3gp", ".mkv", ".webm", ".avi", ".m4v", ".mts", ".m2ts", ".mpg", ".mpeg",
                                         ".wmv" };
    const std::string e = ext_of(path);
    for (const char* k : kinds)
        if (e == k)
            return true;
    return false;
}

// The device's own picture of the item: straight RGBA. False when it has none.
inline bool pixels(const PathStr& path, std::vector<uint8_t>& rgba, int& width, int& height)
{
    if (!media_name(path))
        return false;
    const std::vector<uint8_t> jpeg = mtp::thumbnail(path);
    std::string                error;
    return !jpeg.empty() && dil::decode_image_bytes(jpeg.data(), jpeg.size(), rgba, width, height, error);
}

// The key of its kind's icon. (A folder by what the engine keeps of it: by
// the name's dot, "com.whatsapp" and ".thumbnails" were files.)
inline std::string kind_key(const PathStr& path)
{
    const std::string e = ext_of(path);
    mtp::Info         info;
    if (e.empty() ? !(mtp::stat(path, info) && !info.dir) : (mtp::stat(path, info) && info.dir))
        return "t/";
    return "t" + e;
}

} // namespace devthumb
} // namespace fx

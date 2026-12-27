// The desktop's thumbnails (the freedesktop thumbnail specification): the
// pictures every program keeps for the files it showed, under
// $XDG_CACHE_HOME/thumbnails, by the MD5 of the file's URI -- a video's frame
// or a document's first page when the desktop's file manager was there before.
// One that is missing, or older than its file, is made here for a picture Filo
// can read, and kept there for the others.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace fx {
namespace thumbs {

// A reader for the pictures DIL does not decode (an SVG, a BMP): the file
// fitted into `want` pixels. Set once, before get(); may be left unset.
using Loader = bool (*)(const std::string& file, int want, std::vector<uint8_t>& rgba, int& width, int& height);
void set_loader(Loader fn);

// The thumbnail of the file at `path`, for showing at `want` pixels: straight
// RGBA. False when it has none and none could be made (not a picture, too
// large, unreadable): its icon is shown then. Any thread.
bool get(const std::string& path, int want, std::vector<uint8_t>& rgba, int& width, int& height);

// The cache's file name for a path ("<md5 of its URI>.png"), and the URI.
std::string uri_of(const std::string& path);
std::string name_of(const std::string& uri);

} // namespace thumbs
} // namespace fx

// The picture a program made for another system carries of itself, read out
// of the file -- the same on Windows, Linux and macOS, whose own shells know
// nothing of the others' programs:
//
//   an AppImage    the picture ".DirIcon" names in its file system
//   an APK         the launcher icon its manifest names, from its resources
//   a Linux program with a bare name
//                  the picture a launcher (.desktop) in its folder names
//
// Nothing of the file is run, mounted or unpacked onto the disk, and nothing
// it says is trusted. Slow next to a row's text (the file is opened and read):
// asked on the pictures' worker -- the rows' Images are asynchronous -- never
// on the frame thread.
#pragma once

#include "src/os.h"

#include <cstdint>
#include <string>
#include <vector>

namespace fx {
namespace appicons {

// Whether a file with this extension (".apk"; none: a bare name) may be one of
// them: all a row asks before it wants a picture of its own (icons::own_icon).
bool by_ext(const Char* ext, int len);

// The file's own picture, about `want` pixels a side (0: a row's). False --
// quickly, by the name alone, for any other kind of file -- when it has none
// that could be read. What was found is kept for the file as it is, so asking
// again (another size, another view) opens nothing.
// `theme_icon`: for a Linux program with a bare name whose launcher's Icon is
// no picture's path but a name ("firefox"): that name, for whoever has an icon
// theme to look it up in (src/linux/icons_linux.cpp).
// `a_file`: set when the path is a file of one of these kinds by its name --
// so one with no picture of its own may be given its kind's, with no more asked
// of the system about it (src/win/icons.cpp, src/mac/icons_mac.mm).
bool pixels(const PathStr& path, int want, std::vector<uint8_t>& rgba, int& width, int& height,
            std::string* theme_icon = nullptr, bool* a_file = nullptr);

// Whether pixels() would look at the file at all: by its name alone (and the
// settings), nothing asked of the disk.
bool named(const PathStr& path);

// The two settings (src/config.cpp "list.apkIcons", "list.linuxIcons"): with one
// off, its kind of file is none of these -- by_ext() and pixels() say no.
void set_shown(bool android, bool linux_programs);

// The setting under the second ("list.linuxIconsMost"): a folder with more
// files that have no extension than this is not looked into for them -- none
// of them is opened, and pixels() says no to each. (A name with an extension,
// an .AppImage's, is not counted and not held back.)
void set_most_bare(int files);
int  most_bare();

// Who draws an SVG (Linux: the desktop's own reader). Without one a picture
// that is an SVG is none.
using SvgReader = bool (*)(const std::string& bytes, int want, std::vector<uint8_t>& rgba, int& width, int& height);
void set_svg_reader(SvgReader fn);

} // namespace appicons
} // namespace fx

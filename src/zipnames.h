// A zip entry's name made safe to write under a folder (src/zip.h), as plain
// text work: tests/zipnames_test.cpp.
#pragma once

#include "src/os.h"

#include <vector>

namespace fx {
namespace zip {

// `name`'s parts, none of them "..", a drive or a character the system
// refuses; on Windows a device's name gets a "_" in front ("_CON.txt").
// Empty when nothing is left, or when a part is ".." (the entry would leave
// the folder: refused whole). `back`: a "\" parts the name too, where it is
// otherwise a letter of one (an archive written so on another system).
std::vector<PathStr> safe_parts(const PathStr& name, bool back);

} // namespace zip
} // namespace fx
